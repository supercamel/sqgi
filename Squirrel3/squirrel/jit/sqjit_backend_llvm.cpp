/* LLVM lowering of the shared scalar plan, including whole-function loops.
 * No VM state is written until return: every failed guard can safely replay.
 */
#include "sqpcheader.h"
#include "sqvm.h"
#include "sqbytecode.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqtable.h"
#include "sqarray.h"
#include "sqclass.h"
#include "sqjit_scalar_inline.h"
#include "sqjit_local_array.h"
#include "sqjit_local_graph.h"
#include "sqjit_numeric.h"
#include "sqjit_input_plan.h"
#include "sqjit_numeric_ops.h"
#include "sqjit_dynamic_array.h"
#include "sqjit_object_inline.h"
#include "sqjit_intrinsics.h"
#include "sqjit_feedback.h"
#include "sqjit_llvm_objects.h"
#include "sqjit_llvm_general.h"
#include "sqjit_llvm_compare.h"
#include "sqjit_llvm_float.h"
#include "sqjit_backend.h"
#include "sqjit_leaf.h"
#include "sqjit_context.h"
#include "sqjit_policy.h"
#include "sqjit.h"
#include "sqjit_write_log.h"
#include <llvm-c/Analysis.h>
#include <llvm-c/Core.h>
#include <llvm-c/Error.h>
#include "llvm_jit.h"
#include <llvm-c/Target.h>
#include <llvm-c/Transforms/PassBuilder.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <cstring>
#include <algorithm>
#include <cstdlib>
#include <set>
#include <map>
#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif
extern bool sq_nativeclosure_is_default_len(SQNativeClosure *);
extern bool sq_nativeclosure_is_array_append(SQNativeClosure *);
extern bool sq_nativeclosure_is_base_array(SQNativeClosure *);
extern bool sq_nativeclosure_is_default_tostring(SQNativeClosure *);
extern bool sq_nativeclosure_is_string_slice(SQNativeClosure *);
extern bool sq_nativeclosure_is_string_find(SQNativeClosure *);
extern bool sq_nativeclosure_is_string_tolower(SQNativeClosure *);
extern bool sq_nativeclosure_is_string_toupper(SQNativeClosure *);
extern bool sq_nativeclosure_is_array_join(SQNativeClosure *);
extern bool sq_nativeclosure_is_table_setdelegate(SQNativeClosure *);
extern bool sq_nativeclosure_is_array_filter(SQNativeClosure *);
extern bool sq_nativeclosure_is_array_map(SQNativeClosure *);
extern bool sq_nativeclosure_is_array_reduce(SQNativeClosure *);
extern bool sq_nativeclosure_is_array_sort(SQNativeClosure *);
extern SQFUNCTION sq_std_string_split_fn();

namespace {
struct NumericVector { SQInteger *data; SQUnsignedInteger size,capacity; SQInteger inline_buf[64]; };
void vector_init(NumericVector *v){v->data=v->inline_buf;v->size=0;v->capacity=64;}
void vector_destroy(NumericVector *v){if(v->data && v->data!=v->inline_buf)std::free(v->data);}
SQInteger vector_grow_append(NumericVector *v,SQInteger value){
    if(v->capacity>SIZE_MAX/(2*sizeof(SQInteger)))return 0;
    SQUnsignedInteger capacity=v->capacity?v->capacity*2:8;
    SQInteger *data=nullptr;
    if(v->data==v->inline_buf){
        data=(SQInteger *)std::malloc(capacity*sizeof(SQInteger));
        if(!data)return 0;
        if(v->size)std::memcpy(data,v->inline_buf,v->size*sizeof(SQInteger));
    }else{
        data=(SQInteger *)std::realloc(v->data,capacity*sizeof(SQInteger));
        if(!data)return 0;
    }
    v->data=data;v->capacity=capacity;v->data[v->size++]=value;return 1;
}
SQInteger vector_init_fill(NumericVector *v,SQInteger count,SQInteger fill){
    if(count<0 || (SQUnsignedInteger)count>SIZE_MAX/sizeof(SQInteger))return 0;
    SQUnsignedInteger n=(SQUnsignedInteger)count;
    if(n>v->capacity){
        SQInteger *data=(SQInteger *)std::malloc(n*sizeof(SQInteger));
        if(!data)return 0;
        if(v->data && v->data!=v->inline_buf)std::free(v->data);
        v->data=data;v->capacity=n;
    }
    for(SQUnsignedInteger i=0;i<n;++i)v->data[i]=fill;
    v->size=n;return 1;
}
SQInteger vector_bindings_match(SQSharedState *ss){
    return sq_type(ss->_array_append_closure)==OT_NATIVECLOSURE && sq_nativeclosure_is_array_append(_nativeclosure(ss->_array_append_closure)) &&
        sq_type(ss->_array_len_closure)==OT_NATIVECLOSURE && sq_nativeclosure_is_default_len(_nativeclosure(ss->_array_len_closure));
}
void checked(LLVMErrorRef error) {
    if(!error) return;
    char *message = LLVMGetErrorMessage(error);
    LLVMDisposeErrorMessage(message);
    throw std::runtime_error("LLVM compilation failed");
}
struct Artifact {
    std::shared_ptr<sqgi_llvm::SharedJit> shared_jit;
    LLVMOrcResourceTrackerRef rt = nullptr;
    std::vector<SQJitScalarBinding> bindings;
    std::vector<SQJitNumericBinding> numeric_bindings;
    std::vector<SQJitClassBinding> class_bindings;
    SQJitInputBindings input_bindings;
    SQObjectPtr array_ctor_key;
    std::vector<SQInteger> outer_types;
    SQInteger param_closure_param = -1;
    SQObjectPtr param_closure_proto;
    ~Artifact() { if(shared_jit && rt) shared_jit->remove_rt(rt); }
    static void release(void *p) { delete static_cast<Artifact *>(p); }
};
SQInteger array_ctor_match(Artifact *artifact,SQObjectPtr *stack,SQClosure *closure){
    if(!closure || closure->_env || sq_type(stack[0])!=OT_TABLE)return 0;
    SQObjectPtr val;
    return _table(stack[0])->GetRaw(artifact->array_ctor_key,val) && sq_type(val)==OT_NATIVECLOSURE &&
        !_nativeclosure(val)->_env && sq_nativeclosure_is_base_array(_nativeclosure(val));
}
// No guards may fail after this commit. A missing catch leaves the prior
// error unchanged, even when the function contains a throw on another path.
void publish_caught(SQSharedState *ss, SQInteger kind, SQInteger bits) {
    if(kind == SQ_JIT_SLOT_UNKNOWN) return;
    SQVM *vm = sqjit_context(ss).active_vm;
    if(kind == SQ_JIT_SLOT_FLOAT) {
        SQFloat value;
        std::memcpy(&value, &bits, sizeof(value));
        vm->_lasterror = value;
    } else {
        vm->_lasterror = bits;
        if(kind == SQ_JIT_SLOT_BOOL) vm->_lasterror._type = OT_BOOL;
    }
}
SQInteger read_scalar_outers(SQClosure *closure, SQInteger count, const SQInteger *expected_types, SQInteger *out_values) {
    if(!closure || !closure->_function || closure->_function->_noutervalues != count) return 0;
    for(SQInteger i = 0; i < count; ++i) {
        const SQObjectPtr &ov = closure->_outervalues[i];
        if(sq_type(ov) != OT_OUTER) return 0;
        const SQObjectPtr *vp = _outer(ov)->_valptr;
        if(!vp || (SQInteger)sq_type(*vp) != expected_types[i]) return 0;
        std::memcpy(&out_values[i], &vp->_unVal, sizeof(SQInteger));
    }
    return 1;
}
SQInteger read_param_closure_outers(SQObjectPtr *stack, SQInteger param, SQFunctionProto *expected_proto,
                                    SQInteger count, const SQInteger *expected_types, SQInteger *out_values) {
    if(!stack || !expected_proto || sq_type(stack[param]) != OT_CLOSURE) return 0;
    SQClosure *c = _closure(stack[param]);
    if(c->_env || c->_function != expected_proto) return 0;
    return count > 0 ? read_scalar_outers(c, count, expected_types, out_values) : 1;
}
SQInteger read_string_param(SQObjectPtr *stack, SQInteger param, const SQChar **out_data, SQInteger *out_len) {
    if(!stack || sq_type(stack[param]) != OT_STRING) return 0;
    SQString *s = _string(stack[param]);
    *out_data = s->_val;
    *out_len = s->_len;
    return 1;
}
bool lower_string_params(SQFunctionProto *p, SQObjectPtr *stack, std::vector<SQInteger> &temporary_writes,
                         SQObjectPtr &lowered_out, std::vector<SQInteger> &string_params_out, bool &uses_len_out) {
    lowered_out.Null(); string_params_out.clear(); uses_len_out = false;
    if(!p || !stack || p->_bgenerator || p->_varparams || p->_noutervalues || p->_ndefaultparams ||
       p->_ninstructions <= 0 || p->_ninstructions > 512 || p->_stacksize <= 0 ||
       p->_stacksize >= SQJitLeafPlan::MAX_SCALAR_SLOTS || p->_nparameters < 2 ||
       p->_nparameters > SQJitLeafPlan::MAX_PARAMETERS || p->_nparameters > p->_stacksize) return false;
    std::vector<bool> is_str(p->_stacksize, false);
    for(SQInteger k = 1; k < p->_nparameters; ++k) {
        if(sq_type(stack[k]) == OT_STRING) { is_str[k] = true; string_params_out.push_back(k); }
    }
    if(string_params_out.empty()) return false;
    SQBytecodeAnalysis analysis;
    if(!analysis.Build(p->_instructions, p->_ninstructions, p->_stacksize)) return false;
    std::vector<SQInstruction> code(p->_instructions, p->_instructions + p->_ninstructions);
    std::vector<bool> consumed(p->_ninstructions, false);
    SQInteger scratch = p->_stacksize;
    bool changed = false;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        if(consumed[ip]) continue;
        const auto &i = p->_instructions[ip];
        const auto &f = analysis.facts[ip];
        if(f.target >= p->_ninstructions) return false;
        for(SQInteger r : string_params_out) if(f.writes.test(r)) return false;
        SQInteger str_reg = -1;
        for(SQInteger r : string_params_out) if(f.reads.test(r)) {
            if(str_reg >= 0) return false; // cannot read two string params in one op
            str_reg = r;
        }
        if(str_reg < 0) continue;
        if(i.op == _OP_GET && i._arg1 == str_reg && !is_str[i._arg2]) {
            code[ip] = SQInstruction(SQJIT_OP_STR_GET, i._arg0, i._arg2, str_reg, 0);
            temporary_writes.push_back(ip); changed = true;
        } else if(i.op == _OP_GETK && i._arg2 == str_reg && i._arg1 >= 0 && i._arg1 < p->_nliterals &&
                  sq_type(p->_literals[i._arg1]) == OT_INTEGER) {
            code[ip] = SQInstruction(SQJIT_OP_STR_GET, i._arg0, i._arg1, str_reg, 1);
            temporary_writes.push_back(ip); changed = true;
        } else if(i.op == _OP_PREPCALLK && i._arg2 == str_reg && i._arg1 >= 0 && i._arg1 < p->_nliterals &&
                  sq_type(p->_literals[i._arg1]) == OT_STRING && _string(p->_literals[i._arg1])->_len == 3 &&
                  !memcmp(_stringval(p->_literals[i._arg1]), _SC("len"), 3 * sizeof(SQChar)) &&
                  ip + 1 < p->_ninstructions && !analysis.leaders[ip + 1]) {
            const auto &next = p->_instructions[ip + 1];
            if(next.op != _OP_CALL || next._arg1 != i._arg0 || next._arg2 != i._arg3 || next._arg3 != 1 ||
               i._arg0 == i._arg3) return false;
            if(ip + 2 < p->_ninstructions) {
                for(SQInteger r : {(SQInteger)i._arg0, (SQInteger)i._arg3})
                    if(r != next._arg0 && analysis.live_in[ip + 2].test(r)) return false;
            }
            code[ip] = SQInstruction(_OP_LINE);
            code[ip + 1] = SQInstruction(SQJIT_OP_STR_LEN, next._arg0 == 255 ? scratch : (SQInteger)next._arg0, str_reg);
            consumed[ip + 1] = true;
            temporary_writes.push_back(ip);
            uses_len_out = true; changed = true;
        } else {
            return false;
        }
    }
    if(!changed) return false;
    std::sort(temporary_writes.begin(), temporary_writes.end());
    temporary_writes.erase(std::unique(temporary_writes.begin(), temporary_writes.end()), temporary_writes.end());
    auto result = SQFunctionProto::Create(p->_sharedstate, code.size(), p->_nliterals, p->_nparameters, 0, 0, 0, 0, 0);
    if(!result) return false;
    lowered_out = SQObjectPtr(result);
    result->_stacksize = scratch + 1; result->_bgenerator = false; result->_varparams = 0;
    result->_name = p->_name; result->_sourcename = p->_sourcename;
    std::copy(code.begin(), code.end(), result->_instructions);
    std::copy(p->_literals, p->_literals + p->_nliterals, result->_literals);
    return true;
}
SQInteger temporary_safe(SQJitContext *context) {
    return !context->active_vm || SQJitWriteLog::CanReleaseInContext(*context, context->active_vm->temp_reg);
}
SQInteger numeric_bindings_match(Artifact *artifact,SQObjectPtr *stack,SQClosure *closure) {
    for(const auto &binding:artifact->numeric_bindings){
        if(binding.kind==0 || binding.kind==SQ_JIT_TO_INTEGER){
            auto expected = binding.kind==0 ? sq_native_number_tofloat() : sq_native_number_tointeger();
            if(sqjit_number_delegate_guard(closure, &binding.key, expected)!=SQ_JIT_NATIVE_RETURNED)return 0;
        }
        else {
            if(!closure || closure->_env || sq_type(stack[0])!=OT_TABLE)return 0;
            SQObjectPtr value;
            if(!_table(stack[0])->GetRaw(binding.key,value) || sq_type(value)!=OT_NATIVECLOSURE || _nativeclosure(value)->_env)return 0;
            const auto *spec=sqjit_math_spec(_nativeclosure(value));if(!spec || spec->kind!=binding.kind)return 0;
        }
    }
    return 1;
}
SQInteger class_bindings_match(Artifact *artifact,SQObjectPtr *stack,SQClosure *closure){return sqjit_class_bindings_match(artifact->class_bindings,stack,closure);}
SQInteger read_inputs(Artifact *artifact,SQObjectPtr *stack,SQClosure *closure,SQInteger *values) {
    return artifact->input_bindings.Read(stack,closure,values);
}
SQInteger bindings_match(Artifact *artifact, SQObjectPtr *stack, SQClosure *closure) {
    if(!closure || closure->_env || sq_type(stack[0]) != OT_TABLE) return 0;
    for(const auto &binding : artifact->bindings) {
        const SQObject &expected = _weakref(binding.target)->_obj;
        if(sq_type(expected) != OT_CLOSURE || _closure(expected)->_env) return 0;
        SQObjectPtr actual;
        if(!_table(stack[0])->GetRaw(binding.key, actual) || sq_type(actual) != OT_CLOSURE ||
           _closure(actual) != _closure(expected)) return 0;
    }
    return 1;
}
struct IR {
    LLVMOrcThreadSafeContextRef thread = LLVMOrcCreateNewThreadSafeContext();
    LLVMContextRef context = LLVMOrcThreadSafeContextGetContext(thread);
    LLVMModuleRef module = LLVMModuleCreateWithNameInContext("squirrel_leaf", context);
    LLVMBuilderRef b = LLVMCreateBuilderInContext(context);
    ~IR() {
        LLVMDisposeBuilder(b);
        if(module) LLVMDisposeModule(module);
        LLVMOrcDisposeThreadSafeContext(thread);
    }
};
// Assignment must release a caller's previous managed result, including when
// the result slot aliases an argument. All input loads precede this call.
SQInteger publish(SQObjectPtr *out, SQInteger value, SQInteger kind, SQJitContext *context, SQInteger touched) {
    // Entry proved this drop unobservable. Delay it until successful completion
    // so guard failures and zero-trip paths preserve the interpreter's owners.
    if(touched && context && context->active_vm) context->active_vm->temp_reg.Null();
    if(kind == SQ_JIT_SLOT_FLOAT) {
        SQFloat number; std::memcpy(&number, &value, sizeof(number)); *out = number;
    } else {
        *out = value;
        if(kind == SQ_JIT_SLOT_BOOL) out->_type = OT_BOOL;
    }
    return SQ_JIT_NATIVE_RETURNED;
}
// Ordinary LLVM FP optimizations assume the standard rounding environment.
// Preserve non-default host state by declining execution, never changing it.
SQInteger floating_environment_safe() {
#if defined(__x86_64__) || defined(_M_X64)
    return (_mm_getcsr() & 0xffc0) == 0x1f80;
#elif defined(__aarch64__) && defined(__linux__)
    uint64_t fpcr;
    __asm__ __volatile__("mrs %0, fpcr" : "=r"(fpcr) : : "memory");
    // Conservatively accept only default controls: nearest rounding, gradual
    // underflow, no default-NaN mode or traps (including newer FPCR controls).
    // FPSR contains accumulated status, not controls, and need not be zero.
    return fpcr == 0;
#else
    return 0;
#endif
}
SQInteger run_floating(SQJitNativeObjectFn body, SQObjectPtr *stack, SQObjectPtr *out, SQClosure *closure) {
    if(!floating_environment_safe()) return SQ_JIT_NATIVE_GUARD_FAILED;
    return body(stack, out, closure);
}
#include "sqjit_llvm_strings.inc"
#include "sqjit_llvm_arena_oo.inc"
bool lower(SQFunctionProto *p, SQObjectPtr *stack, SQClosure *closure, SQJitNative *native,
           SQJitCompileAttempt &attempt) {
    static_assert(sizeof(SQFloat) == 8, "LLVM scalar backend requires double precision");
    static_assert(sizeof(SQInteger) == 8, "LLVM scalar backend requires 64-bit integers");
    if(!p)return attempt.Reject(-1,SQ_JIT_REJECT_OPCODE,"missing function");
    const SQInteger original_parameters=p->_nparameters;
    for(SQInteger ip=0;ip<p->_ninstructions;++ip)
        if(p->_instructions[ip].op>=SQJIT_OP_TOFLOAT)
            return attempt.Reject(ip,SQ_JIT_REJECT_OPCODE,"internal numeric IR in original bytecode");
    SQJitInputPlan inputs;
    if(inputs.Build(p,stack,closure))p=inputs.Lowered();
    SQJitScalarInlinePlan inlining;
    if(stack && !SQJitLeafPlan::Eligible(p, true) && inlining.Build(p, stack, closure)) p = inlining.Lowered();
    SQFunctionProto *post_inline_proto = p;
    std::vector<SQInteger> temporary_writes;
    if(inputs.Lowered())temporary_writes=inputs.temporary_writes;
    if(inlining.Lowered()) temporary_writes = inlining.temporary_writes;
    SQObjectPtr closure_lowered;
    if(stack && !SQJitLeafPlan::Eligible(p, true) &&
       sqjit_lower_local_closures(p, stack, closure, inlining.bindings, temporary_writes, closure_lowered)) {
        p = _funcproto(closure_lowered);
    }
    SQObjectPtr trap_lowered;
    bool has_lowered_throws = false;
    if(sqjit_lower_static_traps(p, temporary_writes, trap_lowered, has_lowered_throws)) {
        p = _funcproto(trap_lowered);
    }
    SQJitObjectInlinePlan objects;
    if(objects.Build(p,stack,closure,temporary_writes)){p=objects.Lowered();temporary_writes=objects.temporary_writes;}
    else if(objects.retry)attempt.MarkTransient();
    SQJitNumericPlan numeric;
    if(numeric.Build(p,stack,closure,temporary_writes)){
        p=numeric.Lowered();temporary_writes=numeric.temporary_writes;
    }
    SQJitLocalArrayPlan arrays;
    if(!SQJitLeafPlan::Eligible(p, true) && arrays.Build(p, temporary_writes)) {
        p = arrays.Lowered(); temporary_writes = arrays.temporary_writes;
    }
    SQJitLocalGraphPlan graph;
    if(!SQJitLeafPlan::Eligible(p,true) && graph.Build(p,temporary_writes,stack)) {
        p=graph.Lowered();temporary_writes=graph.temporary_writes;
    }
    SQJitDynamicArrayPlan dynamic;
    if(!SQJitLeafPlan::Eligible(p,true) && dynamic.Build(p,temporary_writes,stack,closure)){
        p=dynamic.Lowered();temporary_writes=dynamic.temporary_writes;
    }
    SQObjectPtr string_lowered;
    std::vector<SQInteger> string_params;
    bool string_param_uses_len = false;
    if(stack && !SQJitLeafPlan::Eligible(p, true) &&
       lower_string_params(p, stack, temporary_writes, string_lowered, string_params, string_param_uses_len)) {
        p = _funcproto(string_lowered);
    }
    if(!stack || !native || !SQJitLeafPlan::Eligible(p, true)) {
        if(stack && native && !inputs.Lowered() && inlining.param_closure.param < 0 &&
           compile_local_strings(post_inline_proto, stack, closure, inlining.bindings, native, attempt)) {
            return true;
        }
        if(stack && native && !inputs.Lowered() && inlining.param_closure.param < 0 &&
           compile_arena_objects(post_inline_proto, stack, closure, native, attempt, inlining)) {
            return true;
        }
        return attempt.Reject(-1, SQ_JIT_REJECT_OPCODE, "LLVM requires a scalar function");
    }
    SQInteger closure_param = inlining.param_closure.param;
    auto is_string_param = [&](SQInteger idx) {
        return std::find(string_params.begin(), string_params.end(), idx) != string_params.end();
    };
    std::vector<SQJitSlotKind> arguments(p->_nparameters, SQ_JIT_SLOT_UNKNOWN);
    for(SQInteger i = 1; i < p->_nparameters; ++i) {
        if(i == closure_param || is_string_param(i)) { arguments[i] = SQ_JIT_SLOT_INT; continue; }
        auto type = sq_type(stack[i]);
        if(type != OT_INTEGER && type != OT_BOOL && type != OT_FLOAT) {
            attempt.MarkTransient();
            return attempt.Reject(-1, SQ_JIT_REJECT_GUARD, "LLVM requires scalar arguments");
        }
        arguments[i] = type == OT_INTEGER ? SQ_JIT_SLOT_INT : type == OT_FLOAT ? SQ_JIT_SLOT_FLOAT : SQ_JIT_SLOT_BOOL;
    }
    std::vector<SQJitSlotKind> outers;
    std::vector<SQInteger> outer_types;
    if(closure_param >= 0) {
        outers = inlining.param_closure.outer_kinds;
        outer_types = inlining.param_closure.outer_types;
    } else if(p->_noutervalues > 0) {
        if(!closure || !closure->_function || closure->_function->_noutervalues != p->_noutervalues)
            return attempt.Reject(-1, SQ_JIT_REJECT_GUARD, "missing closure outers");
        outers.resize(p->_noutervalues);
        outer_types.resize(p->_noutervalues);
        for(SQInteger i = 0; i < p->_noutervalues; ++i) {
            const SQObjectPtr &ov = closure->_outervalues[i];
            if(sq_type(ov) != OT_OUTER || !_outer(ov)->_valptr) {
                attempt.MarkTransient();
                return attempt.Reject(-1, SQ_JIT_REJECT_GUARD, "LLVM requires scalar outers");
            }
            auto type = sq_type(*_outer(ov)->_valptr);
            if(type != OT_INTEGER && type != OT_BOOL && type != OT_FLOAT) {
                attempt.MarkTransient();
                return attempt.Reject(-1, SQ_JIT_REJECT_GUARD, "LLVM requires scalar outers");
            }
            outers[i] = type == OT_INTEGER ? SQ_JIT_SLOT_INT : type == OT_FLOAT ? SQ_JIT_SLOT_FLOAT : SQ_JIT_SLOT_BOOL;
            outer_types[i] = (SQInteger)type;
        }
    }
    SQJitLeafPlan plan;
    if(!plan.Build(p, arguments, true, outers))
        return attempt.Reject(-1, SQ_JIT_REJECT_OPCODE, "LLVM scalar type flow rejected");
    bool floating = plan.return_kind == SQ_JIT_SLOT_FLOAT;
    for(const auto &node : plan.instructions) {
        if(!node.reachable) continue;
        floating = floating || node.result == SQ_JIT_SLOT_FLOAT;
        for(const auto &value : node.incoming) floating = floating || value.kind == SQ_JIT_SLOT_FLOAT;
    }
    std::unique_ptr<Artifact> artifact(new Artifact);
    artifact->bindings = std::move(inlining.bindings);
    artifact->numeric_bindings=std::move(numeric.bindings);
    for(const auto &nb : inlining.numeric_bindings) {
        bool dup = false;
        for(const auto &ex : artifact->numeric_bindings)
            if(ex.kind == nb.kind && sq_type(ex.key) == sq_type(nb.key) && _rawval(ex.key) == _rawval(nb.key)) { dup = true; break; }
        if(!dup) artifact->numeric_bindings.push_back(nb);
    }
    artifact->class_bindings=std::move(objects.bindings);
    artifact->input_bindings=std::move(inputs.bindings);
    artifact->array_ctor_key=sq_type(dynamic.array_ctor_key)==OT_STRING?dynamic.array_ctor_key:objects.array_ctor_key;
    artifact->outer_types=std::move(outer_types);
    artifact->param_closure_param=closure_param;
    artifact->param_closure_proto=inlining.param_closure.proto;
    LLVMErrorRef jit_err = LLVMErrorSuccess;
    artifact->shared_jit = sqgi_llvm::get_or_create_shared_jit(sqjit_context(p->_sharedstate), &jit_err);
    checked(jit_err);
    LLVMOrcLLJITRef jit = artifact->shared_jit->jit;
    {
        std::lock_guard<std::mutex> lock(artifact->shared_jit->mutex);
        if(!artifact->shared_jit->math_bound) {
            // Bind only audited math entries that LLVM intrinsics may call. Do not
            // expose arbitrary process symbols to ordinary Squirrel source.
            const char *math_names[]={nullptr,"sqrt","sin","cos","asin","acos","log","log10","tan","atan","floor","ceil","exp","fabs","atan2","pow"};
            std::vector<LLVMOrcCSymbolMapPair> math_symbols;
            for(unsigned n=1;n<=SQ_NATIVE_MATH_POW;++n){
                const auto *spec=sq_native_math_spec((SQNativeMathKind)n);LLVMOrcCSymbolMapPair symbol{};
                symbol.Name=LLVMOrcLLJITMangleAndIntern(jit,math_names[n]);
                symbol.Sym.Address=spec->unary?(uintptr_t)spec->unary:(uintptr_t)spec->binary;
                symbol.Sym.Flags.GenericFlags=LLVMJITSymbolGenericFlagsExported|LLVMJITSymbolGenericFlagsCallable;
                math_symbols.push_back(symbol);
            }
            auto mu = LLVMOrcAbsoluteSymbols(math_symbols.data(), math_symbols.size());
            auto def_err = LLVMOrcJITDylibDefine(LLVMOrcLLJITGetMainJITDylib(jit), mu);
            if(def_err) { LLVMOrcDisposeMaterializationUnit(mu); checked(def_err); }
            artifact->shared_jit->math_bound = true;
        }
    }
    std::string entry_name = artifact->shared_jit->unique_symbol("squirrel_entry");
    IR ir;
    LLVMSetTarget(ir.module, LLVMOrcLLJITGetTripleString(jit));
    LLVMSetDataLayout(ir.module, LLVMOrcLLJITGetDataLayoutStr(jit));
    auto c = ir.context; auto b = ir.b;
    auto word = LLVMInt64TypeInContext(c), byte = LLVMInt8TypeInContext(c);
    auto real = LLVMDoubleTypeInContext(c);
    auto pointer = LLVMPointerTypeInContext(c, 0);
    LLVMTypeRef params[] = {pointer, pointer, pointer};
    auto fn = LLVMAddFunction(ir.module, floating ? "squirrel_body" : entry_name.c_str(), LLVMFunctionType(word, params, 3, false));
    if(floating) LLVMSetLinkage(fn, LLVMInternalLinkage);
    bool self_recursive = inlining.has_self_calls;
    if(self_recursive && (dynamic.Lowered() || !artifact->input_bindings.nodes.empty() || plan.return_kind == SQ_JIT_SLOT_UNKNOWN))
        return attempt.Reject(-1, SQ_JIT_REJECT_OPCODE, "unsupported self-recursive plan");
    LLVMValueRef self_fn = nullptr;
    LLVMTypeRef self_type = nullptr;
    LLVMBasicBlockRef self_entry = nullptr, self_fail = nullptr;
    if(self_recursive) {
        std::vector<LLVMTypeRef> sp = {word, pointer, pointer};
        for(SQInteger i = 1; i < p->_nparameters; ++i) sp.push_back(word);
        self_type = LLVMFunctionType(word, sp.data(), sp.size(), false);
        self_fn = LLVMAddFunction(ir.module, "squirrel_self", self_type);
        LLVMSetLinkage(self_fn, LLVMInternalLinkage);
        self_entry = LLVMAppendBasicBlockInContext(c, self_fn, "self_entry");
        self_fail = LLVMAppendBasicBlockInContext(c, self_fn, "self_fail");
    }
    LLVMValueRef body_fn = self_recursive ? self_fn : fn;
    auto entry = LLVMAppendBasicBlockInContext(c, fn, "entry");
    auto fail = LLVMAppendBasicBlockInContext(c, fn, "guard_failed");
    std::vector<LLVMBasicBlockRef> blocks(p->_ninstructions);
    for(SQInteger i = 0; i < p->_ninstructions; ++i)
        if(plan.instructions[i].reachable) blocks[i] = LLVMAppendBasicBlockInContext(c, body_fn, "bytecode");
    auto integer = [&](SQInteger v) { return LLVMConstInt(word, (uint64_t)v, true); };
    auto helper_call=[&](uintptr_t address,LLVMTypeRef result,std::vector<LLVMValueRef> args){
        std::vector<LLVMTypeRef> types;for(auto a:args)types.push_back(LLVMTypeOf(a));
        auto type=LLVMFunctionType(result,types.data(),types.size(),false);
        return LLVMBuildCall2(b,type,LLVMConstIntToPtr(integer(address),pointer),args.data(),args.size(),result==LLVMVoidTypeInContext(c)?"":"helper");
    };
    std::vector<LLVMValueRef> vectors;
    if(dynamic.Lowered() && dynamic.vector_count > 0){
        LLVMPositionBuilderAtEnd(b,entry);
        vectors.resize(dynamic.vector_count);
        for(SQInteger v=0;v<dynamic.vector_count;++v){
            vectors[v]=LLVMBuildAlloca(b,LLVMArrayType(byte,sizeof(NumericVector)),"numeric_vector");
            LLVMSetAlignment(vectors[v],alignof(NumericVector));
            helper_call((uintptr_t)&vector_init,LLVMVoidTypeInContext(c),{vectors[v]});
        }
    }
    LLVMPositionBuilderAtEnd(b, fail);
    for(auto v : vectors) helper_call((uintptr_t)&vector_destroy,LLVMVoidTypeInContext(c),{v});
    LLVMBuildRet(b, integer(SQ_JIT_NATIVE_GUARD_FAILED));
    LLVMPositionBuilderAtEnd(b, entry);
    std::vector<LLVMValueRef> locals(p->_stacksize);
    if(!self_recursive) {
        for(auto &local : locals) local = LLVMBuildAlloca(b, word, "local");
    }
    auto touched = LLVMBuildAlloca(b, word, "temporary_touched");
    LLVMBuildStore(b, integer(0), touched);
    LLVMValueRef active_fn = fn;
    LLVMBasicBlockRef active_fail = fail;
    auto guard = [&](LLVMValueRef ok) {
        auto next = LLVMAppendBasicBlockInContext(c, active_fn, "guard_ok");
        LLVMBuildCondBr(b, ok, next, active_fail); LLVMPositionBuilderAtEnd(b, next);
    };
    auto address = [&](SQInteger slot, size_t field) {
        auto offset = integer(slot * sizeof(SQObjectPtr) + field);
        return LLVMBuildGEP2(b, byte, LLVMGetParam(fn, 0), &offset, 1, "slot");
    };
    LLVMValueRef error_kind = nullptr, error_bits = nullptr;
    if(has_lowered_throws) {
        error_kind = LLVMBuildAlloca(b, word, "caught_kind");
        error_bits = LLVMBuildAlloca(b, word, "caught_bits");
        LLVMBuildStore(b, integer(SQ_JIT_SLOT_UNKNOWN), error_kind);
        LLVMBuildStore(b, integer(0), error_bits);
        auto ex_ok = helper_call((uintptr_t)&sqjit_can_defer_caught_error, word, {LLVMConstIntToPtr(integer((uintptr_t)p->_sharedstate), pointer)});
        guard(LLVMBuildICmp(b, LLVMIntNE, ex_ok, integer(0), "can_defer_caught_error"));
    }
    if(!vectors.empty()){
        auto result=helper_call((uintptr_t)&vector_bindings_match,word,{LLVMConstIntToPtr(integer((uintptr_t)p->_sharedstate),pointer)});
        guard(LLVMBuildICmp(b,LLVMIntNE,result,integer(0),"array_bindings_valid"));
    }
    if(sq_type(artifact->array_ctor_key)==OT_STRING){
        auto ctor_ok=helper_call((uintptr_t)&array_ctor_match,word,{LLVMConstIntToPtr(integer((uintptr_t)artifact.get()),pointer),LLVMGetParam(fn,0),LLVMGetParam(fn,2)});
        guard(LLVMBuildICmp(b,LLVMIntNE,ctor_ok,integer(0),"array_ctor_valid"));
    }
    if(!temporary_writes.empty()) {
        // GET/PREPCALL normally overwrite the VM's temporary. A potentially final, observable
        // previous owner must be released by the interpreter at its normal
        // point, before any binding lookup or scalarized array operation.
        LLVMTypeRef types[] = {pointer};
        auto type = LLVMFunctionType(word, types, 1, false);
        auto target = LLVMConstIntToPtr(integer((uintptr_t)&temporary_safe), pointer);
        LLVMValueRef args[] = {LLVMConstIntToPtr(integer((uintptr_t)&sqjit_context(p->_sharedstate)), pointer)};
        guard(LLVMBuildICmp(b, LLVMIntNE, LLVMBuildCall2(b, type, target, args, 1, "temporary"), integer(0), "temporary_safe"));
    }
    if(!artifact->bindings.empty()) {
        LLVMTypeRef types[] = {pointer, pointer, pointer};
        auto type = LLVMFunctionType(word, types, 3, false);
        auto target = LLVMConstIntToPtr(integer((uintptr_t)&bindings_match), pointer);
        LLVMValueRef args[] = {LLVMConstIntToPtr(integer((uintptr_t)artifact.get()), pointer), LLVMGetParam(fn, 0), LLVMGetParam(fn, 2)};
        guard(LLVMBuildICmp(b, LLVMIntNE, LLVMBuildCall2(b, type, target, args, 3, "bindings"), integer(0), "bindings_valid"));
    }
    if(graph.string_length || graph.array_length || graph.table_setdelegate || string_param_uses_len){
        LLVMTypeRef types[]={pointer,word};auto type=LLVMFunctionType(word,types,2,false);
        auto target=LLVMConstIntToPtr(integer((uintptr_t)&sqjit_graph_lengths_match),pointer);
        LLVMValueRef args[]={LLVMConstIntToPtr(integer((uintptr_t)p->_sharedstate),pointer),integer(((graph.string_length||string_param_uses_len)?1:0)|(graph.array_length?2:0)|(graph.table_setdelegate?4:0))};
        guard(LLVMBuildICmp(b,LLVMIntNE,LLVMBuildCall2(b,type,target,args,2,"length_bindings"),integer(0),"length_bindings_valid"));
    }
    if(!artifact->numeric_bindings.empty()){
        LLVMTypeRef types[]={pointer,pointer,pointer};auto type=LLVMFunctionType(word,types,3,false);
        auto target=LLVMConstIntToPtr(integer((uintptr_t)&numeric_bindings_match),pointer);
        LLVMValueRef args[]={LLVMConstIntToPtr(integer((uintptr_t)artifact.get()),pointer),LLVMGetParam(fn,0),LLVMGetParam(fn,2)};
        guard(LLVMBuildICmp(b,LLVMIntNE,LLVMBuildCall2(b,type,target,args,3,"numeric_bindings"),integer(0),"numeric_bindings_valid"));
    }
    if(!artifact->class_bindings.empty()){
        auto result=helper_call((uintptr_t)&class_bindings_match,word,{LLVMConstIntToPtr(integer((uintptr_t)artifact.get()),pointer),LLVMGetParam(fn,0),LLVMGetParam(fn,2)});
        guard(LLVMBuildICmp(b,LLVMIntNE,result,integer(0),"class_bindings_valid"));
    }
    LLVMValueRef outer_values = nullptr;
    if(closure_param >= 0) {
        if(!artifact->outer_types.empty()) {
            outer_values = LLVMBuildAlloca(b, LLVMArrayType(word, artifact->outer_types.size()), "scalar_outers");
            LLVMSetAlignment(outer_values, alignof(SQInteger));
        }
        auto ok = helper_call((uintptr_t)&read_param_closure_outers, word, {
            LLVMGetParam(fn, 0),
            integer(closure_param),
            LLVMConstIntToPtr(integer((uintptr_t)_funcproto(artifact->param_closure_proto)), pointer),
            integer((SQInteger)artifact->outer_types.size()),
            LLVMConstIntToPtr(integer((uintptr_t)(artifact->outer_types.empty() ? nullptr : artifact->outer_types.data())), pointer),
            outer_values ? outer_values : LLVMConstNull(pointer)
        });
        guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "param_closure_valid"));
    } else if(!artifact->outer_types.empty()) {
        outer_values = LLVMBuildAlloca(b, LLVMArrayType(word, artifact->outer_types.size()), "scalar_outers");
        LLVMSetAlignment(outer_values, alignof(SQInteger));
        auto ok = helper_call((uintptr_t)&read_scalar_outers, word, {
            LLVMGetParam(fn, 2),
            integer((SQInteger)artifact->outer_types.size()),
            LLVMConstIntToPtr(integer((uintptr_t)artifact->outer_types.data()), pointer),
            outer_values
        });
        guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "outers_valid"));
    }
    LLVMValueRef input_values=nullptr;
    if(!artifact->input_bindings.nodes.empty()) {
        input_values=LLVMBuildAlloca(b,LLVMArrayType(word,artifact->input_bindings.nodes.size()),"object_inputs");
        LLVMSetAlignment(input_values,alignof(SQInteger));
        auto result=helper_call((uintptr_t)&read_inputs,word,{
            LLVMConstIntToPtr(integer((uintptr_t)artifact.get()),pointer),LLVMGetParam(fn,0),LLVMGetParam(fn,2),input_values});
        guard(LLVMBuildICmp(b,LLVMIntNE,result,integer(0),"object_inputs_valid"));
    }
    std::vector<LLVMValueRef> str_ptrs(p->_nparameters, nullptr), str_lens(p->_nparameters, nullptr);
    std::vector<LLVMValueRef> entry_args;
    for(SQInteger i = 1; i < p->_nparameters; ++i) {
        if(i == closure_param) {
            if(self_recursive) entry_args.push_back(integer(0));
            else LLVMBuildStore(b, integer(0), locals[i]);
            continue;
        }
        if(is_string_param(i)) {
            auto dp = LLVMBuildAlloca(b, pointer, "str_data");
            auto lp = LLVMBuildAlloca(b, word, "str_len");
            auto ok = helper_call((uintptr_t)&read_string_param, word, {LLVMGetParam(fn, 0), integer(i), dp, lp});
            guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "str_param_valid"));
            str_ptrs[i] = LLVMBuildLoad2(b, pointer, dp, "sdata");
            str_lens[i] = LLVMBuildLoad2(b, word, lp, "slen");
            if(self_recursive) entry_args.push_back(integer(0));
            else LLVMBuildStore(b, integer(0), locals[i]);
            continue;
        }
        auto tagType = LLVMIntTypeInContext(c, sizeof(SQObjectType) * 8);
        auto tag = LLVMBuildLoad2(b, tagType, address(i, offsetof(SQObject, _type)), "tag");
        guard(LLVMBuildICmp(b, LLVMIntEQ, tag, LLVMConstInt(tagType, sqjit_scalar_type(arguments[i]), false), "type_guard"));
        auto val = LLVMBuildLoad2(b, word, address(i, offsetof(SQObject, _unVal)), "argument");
        if(self_recursive) entry_args.push_back(val);
        else LLVMBuildStore(b, val, locals[i]);
    }
    if(self_recursive) {
        auto ok_out = LLVMBuildAlloca(b, byte, "self_ok");
        LLVMBuildStore(b, LLVMConstInt(byte, 1, false), ok_out);
        std::vector<LLVMValueRef> call_args = {integer(0), ok_out, touched};
        for(auto a : entry_args) call_args.push_back(a);
        auto res = LLVMBuildCall2(b, self_type, self_fn, call_args.data(), call_args.size(), "self_result");
        guard(LLVMBuildICmp(b, LLVMIntNE, LLVMBuildLoad2(b, byte, ok_out, "ok"), LLVMConstInt(byte, 0, false), "self_ok_check"));
        LLVMTypeRef ptypes[] = {pointer, word, word, pointer, word};
        auto ptype = LLVMFunctionType(word, ptypes, 5, false);
        auto ptarget = LLVMConstIntToPtr(integer((uintptr_t)&publish), pointer);
        LLVMValueRef pargs[] = {LLVMGetParam(fn, 1), res, integer(plan.return_kind),
            LLVMConstIntToPtr(integer((uintptr_t)&sqjit_context(p->_sharedstate)), pointer),
            LLVMBuildLoad2(b, word, touched, "temporary_was_touched")};
        LLVMBuildRet(b, LLVMBuildCall2(b, ptype, ptarget, pargs, 5, "publish"));

        LLVMPositionBuilderAtEnd(b, self_fail);
        LLVMBuildStore(b, LLVMConstInt(byte, 0, false), LLVMGetParam(self_fn, 1));
        LLVMBuildRet(b, integer(0));

        LLVMPositionBuilderAtEnd(b, self_entry);
        active_fn = self_fn; active_fail = self_fail;
        touched = LLVMGetParam(self_fn, 2);
        for(auto &local : locals) local = LLVMBuildAlloca(b, word, "local");
        guard(LLVMBuildICmp(b, LLVMIntSLT, LLVMGetParam(self_fn, 0), integer(512), "depth_ok"));
        for(SQInteger i = 1; i < p->_nparameters; ++i)
            LLVMBuildStore(b, LLVMGetParam(self_fn, 2 + i), locals[i]);
    }
    LLVMBuildBr(b, blocks[0]);
    auto load = [&](SQInteger slot) { return LLVMBuildLoad2(b, word, locals[slot], "value"); };
    auto store = [&](SQInteger slot, LLVMValueRef value) { LLVMBuildStore(b, value, locals[slot]); };
    auto literal = [&](SQInteger index) {
        SQInteger bits;
        std::memcpy(&bits, &p->_literals[index]._unVal, sizeof(bits));
        return integer(bits);
    };
    auto cmp = [&](unsigned op, SQInteger left_slot, SQInteger right_slot, SQInteger ip) {
        auto left = load(left_slot), right = load(right_slot);
        const auto &types = plan.instructions[ip].incoming;
        auto left_kind = types[left_slot].kind, right_kind = types[right_slot].kind;
        if(left_kind == SQ_JIT_SLOT_FLOAT || right_kind == SQ_JIT_SLOT_FLOAT) {
            auto a = left_kind == SQ_JIT_SLOT_FLOAT ? LLVMBuildBitCast(b, left, real, "float_left") : LLVMBuildSIToFP(b, left, real, "convert_left");
            auto z = right_kind == SQ_JIT_SLOT_FLOAT ? LLVMBuildBitCast(b, right, real, "float_right") : LLVMBuildSIToFP(b, right, real, "convert_right");
            return sqjit_llvm_float_order(b, word, op, a, z, left_kind == right_kind);
        }
        LLVMIntPredicate predicate = op == CMP_G ? LLVMIntSGT : op == CMP_GE ? LLVMIntSGE : op == CMP_L ? LLVMIntSLT : LLVMIntSLE;
        return LLVMBuildICmp(b, predicate, left, right, "compare");
    };
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        if(!plan.instructions[ip].reachable) continue;
        attempt.SetIP(ip);
        LLVMPositionBuilderAtEnd(b, blocks[ip]);
        if(std::binary_search(temporary_writes.begin(), temporary_writes.end(), ip)) LLVMBuildStore(b, integer(1), touched);
        const auto &i = p->_instructions[ip];
        bool terminal = false;
        switch(i.op) {
        case SQJIT_OP_CAUGHT:
            if(!has_lowered_throws || self_recursive) return attempt.Reject(ip, SQ_JIT_REJECT_OPCODE, "untracked catch");
            LLVMBuildStore(b, load(i._arg0), error_bits);
            LLVMBuildStore(b, integer(plan.instructions[ip].incoming[i._arg0].kind), error_kind);
            break;
        case SQJIT_OP_VECTOR_APPEND:case SQJIT_OP_VECTOR_GET:case SQJIT_OP_VECTOR_LEN:
        case SQJIT_OP_VECTOR_SET:case SQJIT_OP_VECTOR_ALLOC:{
            SQInteger vidx = i.op == SQJIT_OP_VECTOR_LEN ? i._arg1 :
                (i.op == SQJIT_OP_VECTOR_SET || i.op == SQJIT_OP_VECTOR_ALLOC) ? i._arg3 : i._arg2;
            if(vidx < 0 || vidx >= (SQInteger)vectors.size()) return attempt.Reject(ip,SQ_JIT_REJECT_OPCODE,"missing private vector");
            LLVMValueRef vec = vectors[vidx];
            auto field=[&](size_t offset){auto n=integer(offset);return LLVMBuildGEP2(b,byte,vec,&n,1,"vector_field");};
            auto sizep=field(offsetof(NumericVector,size)),datap=field(offsetof(NumericVector,data));
            auto size=LLVMBuildLoad2(b,word,sizep,"size");
            if(i.op==SQJIT_OP_VECTOR_LEN){store(i._arg0,size);break;}
            if(i.op==SQJIT_OP_VECTOR_GET){
                auto index=i._arg3?literal(i._arg1):load(i._arg1);
                guard(LLVMBuildICmp(b,LLVMIntULT,index,size,"index_valid"));
                auto data=LLVMBuildLoad2(b,pointer,datap,"elements"),cell=LLVMBuildGEP2(b,word,data,&index,1,"element");
                store(i._arg0,LLVMBuildLoad2(b,word,cell,"value"));break;
            }
            if(i.op==SQJIT_OP_VECTOR_SET){
                auto index=load(i._arg1),value=load(i._arg2);
                guard(LLVMBuildICmp(b,LLVMIntULT,index,size,"index_valid"));
                auto data=LLVMBuildLoad2(b,pointer,datap,"elements"),cell=LLVMBuildGEP2(b,word,data,&index,1,"element");
                LLVMBuildStore(b,value,cell);store(i._arg0,value);break;
            }
            if(i.op==SQJIT_OP_VECTOR_ALLOC){
                auto count=load(i._arg1),fill=load(i._arg2);
                auto ok=helper_call((uintptr_t)&vector_init_fill,word,{vec,count,fill});
                guard(LLVMBuildICmp(b,LLVMIntNE,ok,integer(0),"vector_allocated"));
                store(i._arg0,integer(0));break;
            }
            auto value=load(i._arg1),capacity=LLVMBuildLoad2(b,word,field(offsetof(NumericVector,capacity)),"capacity");
            auto fast=LLVMAppendBasicBlockInContext(c,active_fn,"append"),grow=LLVMAppendBasicBlockInContext(c,active_fn,"grow"),done=LLVMAppendBasicBlockInContext(c,active_fn,"appended");
            LLVMBuildCondBr(b,LLVMBuildICmp(b,LLVMIntULT,size,capacity,"room"),fast,grow);
            LLVMPositionBuilderAtEnd(b,grow);auto ok=helper_call((uintptr_t)&vector_grow_append,word,{vec,value});
            guard(LLVMBuildICmp(b,LLVMIntNE,ok,integer(0),"grown"));LLVMBuildBr(b,done);
            LLVMPositionBuilderAtEnd(b,fast);auto data=LLVMBuildLoad2(b,pointer,datap,"elements"),cell=LLVMBuildGEP2(b,word,data,&size,1,"element");
            LLVMBuildStore(b,value,cell);LLVMBuildStore(b,LLVMBuildAdd(b,size,integer(1),"next_size"),sizep);LLVMBuildBr(b,done);
            LLVMPositionBuilderAtEnd(b,done);store(i._arg0,integer(0));break;
        }
        case SQJIT_OP_STR_LEN: {
            if(i._arg1 < 1 || i._arg1 >= (SQInteger)str_lens.size() || !str_lens[i._arg1])
                return attempt.Reject(ip, SQ_JIT_REJECT_OPCODE, "missing string param");
            store(i._arg0, str_lens[i._arg1]);
            break;
        }
        case SQJIT_OP_STR_GET: {
            if(i._arg2 < 1 || i._arg2 >= (SQInteger)str_ptrs.size() || !str_ptrs[i._arg2])
                return attempt.Reject(ip, SQ_JIT_REJECT_OPCODE, "missing string param");
            auto idx = i._arg3 ? literal(i._arg1) : load(i._arg1);
            guard(LLVMBuildICmp(b, LLVMIntULT, idx, str_lens[i._arg2], "str_idx_valid"));
            auto cell = LLVMBuildGEP2(b, byte, str_ptrs[i._arg2], &idx, 1, "str_ch_ptr");
            auto ch = LLVMBuildZExt(b, LLVMBuildLoad2(b, byte, cell, "str_ch"), word, "str_ch64");
            store(i._arg0, ch);
            break;
        }
        case SQJIT_OP_TOFLOAT:{
            auto value=load(i._arg1);
            if(plan.instructions[ip].incoming[i._arg1].kind!=SQ_JIT_SLOT_FLOAT)
                value=LLVMBuildBitCast(b,LLVMBuildSIToFP(b,value,real,"tofloat"),word,"float_bits");
            store(i._arg0,value);break;
        }
        case SQJIT_OP_MATH:{
            const auto *spec=sq_native_math_spec((SQNativeMathKind)i._arg3);
            const char *names[]={nullptr,"llvm.sqrt","llvm.sin","llvm.cos",nullptr,nullptr,"llvm.log","llvm.log10",nullptr,nullptr,"llvm.floor","llvm.ceil","llvm.exp","llvm.fabs",nullptr,"llvm.pow"};
            LLVMValueRef args[2];SQInteger regs[]={i._arg1,i._arg2};
            for(SQInteger n=0;n<spec->nargs;++n){auto v=load(regs[n]);args[n]=plan.instructions[ip].incoming[regs[n]].kind==SQ_JIT_SLOT_FLOAT?LLVMBuildBitCast(b,v,real,"math_arg"):LLVMBuildSIToFP(b,v,real,"math_convert");}
            LLVMTypeRef types[]={real,real};auto type=LLVMFunctionType(real,types,spec->nargs,false);LLVMValueRef target;
            if(names[i._arg3]){
                auto id=LLVMLookupIntrinsicID(names[i._arg3],strlen(names[i._arg3]));
                target=LLVMGetIntrinsicDeclaration(ir.module,id,&real,1);
            }else target=LLVMConstIntToPtr(integer(spec->unary?(uintptr_t)spec->unary:(uintptr_t)spec->binary),pointer);
            auto value=LLVMBuildCall2(b,type,target,args,spec->nargs,"math");
            store(i._arg0,LLVMBuildBitCast(b,value,word,"math_bits"));break;
        }
        case _OP_LINE: break;
        case _OP_LOADINT: store(i._arg0, integer((SQInt32)i._arg1)); break;
        case _OP_LOADFLOAT: return attempt.Reject(ip, SQ_JIT_REJECT_OPCODE, "32-bit float bytecode is unsupported");
        case _OP_LOADBOOL: store(i._arg0, integer(i._arg1 != 0)); break;
        case SQJIT_OP_INPUT_LOAD: {
            if(!input_values || i._arg1<0 || size_t(i._arg1)>=artifact->input_bindings.nodes.size())
                return attempt.Reject(ip,SQ_JIT_REJECT_OPCODE,"missing object input binding");
            auto index=integer(i._arg1);
            store(i._arg0,LLVMBuildLoad2(b,word,LLVMBuildGEP2(b,word,input_values,&index,1,"object_input"),"input_bits"));
            break;
        }
        case _OP_LOAD: store(i._arg0, literal(i._arg1)); break;
        case _OP_DLOAD: store(i._arg0, literal(i._arg1)); store(i._arg2, literal(i._arg3)); break;
        case _OP_MOVE: case _OP_DMOVE:
            store(i._arg0, load(i._arg1));
            if(i.op == _OP_DMOVE) store(i._arg2, load(i._arg3));
            break;
        case _OP_INCL: case _OP_PINCL: {
            auto old = load(i._arg1);
            if(i.op == _OP_PINCL) store(i._arg0, old);
            store(i._arg1, LLVMBuildAdd(b, old, integer((signed char)i._arg3), "increment"));
            break;
        }
        case _OP_NEG: {
            if(plan.instructions[ip].result == SQ_JIT_SLOT_FLOAT) {
                auto v = LLVMBuildFNeg(b, LLVMBuildBitCast(b, load(i._arg1), real, "fneg_in"), "fneg");
                store(i._arg0, LLVMBuildBitCast(b, v, word, "fneg_bits"));
            } else {
                store(i._arg0, LLVMBuildNeg(b, load(i._arg1), "negate"));
            }
            break;
        }
        case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD: {
            auto left = load(i._arg2), right = load(i._arg1);
            LLVMValueRef value;
            if(plan.instructions[ip].result == SQ_JIT_SLOT_FLOAT) {
                const auto &types = plan.instructions[ip].incoming;
                left = types[i._arg2].kind == SQ_JIT_SLOT_FLOAT ? LLVMBuildBitCast(b, left, real, "float_left") : LLVMBuildSIToFP(b, left, real, "convert_left");
                right = types[i._arg1].kind == SQ_JIT_SLOT_FLOAT ? LLVMBuildBitCast(b, right, real, "float_right") : LLVMBuildSIToFP(b, right, real, "convert_right");
                if(i.op == _OP_ADD) value = LLVMBuildFAdd(b, left, right, "float_add");
                else if(i.op == _OP_SUB) value = LLVMBuildFSub(b, left, right, "float_subtract");
                else if(i.op == _OP_MUL) value = LLVMBuildFMul(b, left, right, "float_multiply");
                else value = LLVMBuildFDiv(b, left, right, "float_divide");
                value = LLVMBuildBitCast(b, value, word, "float_bits");
            } else if(i.op == _OP_DIV || i.op == _OP_MOD) {
                guard(LLVMBuildICmp(b, LLVMIntNE, right, integer(0), "nonzero"));
                auto overflow = LLVMBuildAnd(b,
                    LLVMBuildICmp(b, LLVMIntEQ, left, integer(INT64_MIN), "minimum"),
                    LLVMBuildICmp(b, LLVMIntEQ, right, integer(-1), "minus_one"), "overflow");
                guard(LLVMBuildNot(b, overflow, "safe_division"));
                value = i.op == _OP_DIV ? LLVMBuildSDiv(b, left, right, "divide") : LLVMBuildSRem(b, left, right, "remainder");
            } else if(i.op == _OP_ADD) value = LLVMBuildAdd(b, left, right, "add");
            else if(i.op == _OP_SUB) value = LLVMBuildSub(b, left, right, "subtract");
            else value = LLVMBuildMul(b, left, right, "multiply");
            store(i._arg0, value); break;
        }
        case _OP_BITW: {
            auto left = load(i._arg2), right = load(i._arg1);
            LLVMValueRef value;
            if(i._arg3 == BW_AND) value = LLVMBuildAnd(b, left, right, "band");
            else if(i._arg3 == BW_OR) value = LLVMBuildOr(b, left, right, "bor");
            else if(i._arg3 == BW_XOR) value = LLVMBuildXor(b, left, right, "bxor");
            else {
                right = LLVMBuildAnd(b, right, integer(63), "shift_count");
                if(i._arg3 == BW_SHIFTL) value = LLVMBuildShl(b, left, right, "shl");
                else if(i._arg3 == BW_SHIFTR) value = LLVMBuildAShr(b, left, right, "ashr");
                else value = LLVMBuildLShr(b, left, right, "lshr");
            }
            store(i._arg0, value); break;
        }
        case _OP_BWNOT:
            store(i._arg0, LLVMBuildNot(b, load(i._arg1), "bwnot")); break;
        case _OP_NOT: {
            LLVMValueRef falsy;
            if(plan.instructions[ip].incoming[i._arg1].kind == SQ_JIT_SLOT_FLOAT) {
                auto fv = LLVMBuildBitCast(b, load(i._arg1), real, "float_val");
                falsy = LLVMBuildFCmp(b, LLVMRealOEQ, fv, LLVMConstReal(real, 0.0), "fzero");
            } else {
                falsy = LLVMBuildICmp(b, LLVMIntEQ, load(i._arg1), integer(0), "izero");
            }
            store(i._arg0, LLVMBuildZExt(b, falsy, word, "lnot")); break;
        }
        case _OP_GETOUTER: {
            if(!outer_values) return attempt.Reject(ip, SQ_JIT_REJECT_OPCODE, "missing outer values");
            auto idx = integer(i._arg1);
            auto cell = LLVMBuildGEP2(b, word, outer_values, &idx, 1, "outer_cell");
            store(i._arg0, LLVMBuildLoad2(b, word, cell, "outer_val"));
            break;
        }
        case _OP_EQ: case _OP_NE: {
            auto value = LLVMBuildICmp(b, i.op == _OP_EQ ? LLVMIntEQ : LLVMIntNE,
                load(i._arg2), i._arg3 ? literal(i._arg1) : load(i._arg1), "equal");
            store(i._arg0, LLVMBuildZExt(b, value, word, "boolean")); break;
        }
        case _OP_CMP:
            store(i._arg0, LLVMBuildZExt(b, cmp(i._arg3, i._arg2, i._arg1, ip), word, "boolean")); break;
        case _OP_AND: case _OP_OR: {
            auto cond = LLVMBuildICmp(b, i.op == _OP_AND ? LLVMIntEQ : LLVMIntNE, load(i._arg2), integer(0), "short");
            auto taken = LLVMAppendBasicBlockInContext(c, active_fn, "short_taken");
            LLVMBuildCondBr(b, cond, taken, blocks[ip + 1]);
            LLVMPositionBuilderAtEnd(b, taken);
            store(i._arg0, load(i._arg2));
            LLVMBuildBr(b, blocks[ip + 1 + i._arg1]);
            terminal = true; break;
        }
        case SQJIT_OP_SELF_CALL: {
            if(!self_recursive) return attempt.Reject(ip, SQ_JIT_REJECT_OPCODE, "unexpected self call");
            std::vector<LLVMValueRef> args = {
                LLVMBuildAdd(b, LLVMGetParam(self_fn, 0), integer(1), "next_depth"),
                LLVMGetParam(self_fn, 1),
                LLVMGetParam(self_fn, 2)
            };
            for(SQInteger n = 1; n < i._arg2; ++n) args.push_back(load(i._arg1 + n));
            auto res = LLVMBuildCall2(b, self_type, self_fn, args.data(), args.size(), "self_call");
            guard(LLVMBuildICmp(b, LLVMIntNE, LLVMBuildLoad2(b, byte, LLVMGetParam(self_fn, 1), "ok"), LLVMConstInt(byte, 0, false), "self_call_ok"));
            if(i._arg3) { LLVMBuildRet(b, res); terminal = true; }
            else if(i._arg0 != 255) store(i._arg0, res);
            break;
        }
        case _OP_JCMP: case _OP_JZ: {
            auto condition = i.op == _OP_JCMP ? cmp(i._arg3, i._arg2, i._arg0, ip) :
                LLVMBuildICmp(b, LLVMIntNE, load(i._arg0), integer(0), "truth");
            LLVMBuildCondBr(b, condition, blocks[ip + 1], blocks[ip + 1 + i._arg1]);
            terminal = true; break;
        }
        case _OP_JMP: LLVMBuildBr(b, blocks[ip + 1 + i._arg1]); terminal = true; break;
        case _OP_RETURN: {
            if(self_recursive) {
                LLVMBuildRet(b, load(i._arg1));
                terminal = true; break;
            }
            for(auto v : vectors) helper_call((uintptr_t)&vector_destroy,LLVMVoidTypeInContext(c),{v});
            if(has_lowered_throws)
                helper_call((uintptr_t)&publish_caught, LLVMVoidTypeInContext(c),
                    {LLVMConstIntToPtr(integer((uintptr_t)p->_sharedstate), pointer),
                     LLVMBuildLoad2(b, word, error_kind, "last_error_kind"),
                     LLVMBuildLoad2(b, word, error_bits, "last_error_bits")});
            LLVMTypeRef types[] = {pointer, word, word, pointer, word};
            auto type = LLVMFunctionType(word, types, 5, false);
            auto target = LLVMConstIntToPtr(integer((uintptr_t)&publish), pointer);
            LLVMValueRef args[] = {LLVMGetParam(fn, 1), load(i._arg1), integer(plan.instructions[ip].incoming[i._arg1].kind),
                LLVMConstIntToPtr(integer((uintptr_t)&sqjit_context(p->_sharedstate)), pointer),
                LLVMBuildLoad2(b, word, touched, "temporary_was_touched")};
            LLVMBuildRet(b, LLVMBuildCall2(b, type, target, args, 5, "publish"));
            terminal = true; break;
        }
        default: return attempt.Reject(ip, SQ_JIT_REJECT_OPCODE, "LLVM leaf opcode not implemented");
        }
        if(!terminal) LLVMBuildBr(b, blocks[ip + 1]);
    }
    if(floating) {
        // Keep the environment guard outside the optimized FP body. Ordinary
        // LLVM FP operations are speculatable, so an IR branch alone cannot
        // prevent arithmetic moving ahead of the guard and trapping under a
        // host's unmasked exceptions. The opaque C++ call is the boundary.
        auto wrapper = LLVMAddFunction(ir.module, entry_name.c_str(), LLVMFunctionType(word, params, 3, false));
        auto block = LLVMAppendBasicBlockInContext(c, wrapper, "floating_entry");
        LLVMPositionBuilderAtEnd(b, block);
        LLVMTypeRef types[] = {pointer, pointer, pointer, pointer};
        auto type = LLVMFunctionType(word, types, 4, false);
        auto target = LLVMConstIntToPtr(integer((uintptr_t)&run_floating), pointer);
        LLVMValueRef args[] = {fn, LLVMGetParam(wrapper, 0), LLVMGetParam(wrapper, 1), LLVMGetParam(wrapper, 2)};
        LLVMBuildRet(b, LLVMBuildCall2(b, type, target, args, 4, "guarded_floating_body"));
    }
    char *error = nullptr;
    if(LLVMVerifyModule(ir.module, LLVMReturnStatusAction, &error)) {
        LLVMDisposeMessage(error);
        return attempt.Reject(-1, SQ_JIT_REJECT_RESOURCE, "LLVM IR verification failed");
    }
    LLVMDisposeMessage(error);
    if(floating) checked(sqjit_llvm_fold_float_chains(ir.module));
    checked(artifact->shared_jit->run_o2_passes(ir.module));
    auto module = LLVMOrcCreateNewThreadSafeModule(ir.module, ir.thread); ir.module = nullptr;
    LLVMOrcExecutorAddress code = 0;
    {
        std::lock_guard<std::mutex> lock(artifact->shared_jit->mutex);
        artifact->rt = LLVMOrcJITDylibCreateResourceTracker(LLVMOrcLLJITGetMainJITDylib(jit));
        checked(sqgi_llvm::add_module_with_rt(jit, artifact->rt, module, artifact->shared_jit->get_target_machine_locked()));
        checked(LLVMOrcLLJITLookup(jit, &code, entry_name.c_str()));
    }
    native->_code.SetExternal((void *)(uintptr_t)code, artifact.release(), Artifact::release);
    native->_stack_live_slots = inputs.Lowered()?original_parameters:p->_nparameters;
    native->_stack_storage_slots = native->_stack_live_slots;
    return true;
}
}
SQJitCompileResult sqjit_backend_compile_proto(SQFunctionProto *p, SQObjectPtr *stack,
    SQClosure *closure, SQJitNative *native, bool allow_side_exits) {
    SQJitCompileAttempt attempt(p, SQ_JIT_BACKEND_LLVM);
    try {
        if(lower(p,stack,closure,native,attempt))return attempt.Finish(true);
        if(native && !native->_scalarized && sqjit_llvm_table_predicate_compile(p,native))
            return SQJitCompileResult::Success(SQ_JIT_BACKEND_LLVM);
        if(allow_side_exits && !native->_scalarized && sqjit_context(p->_sharedstate).precise_exits) {
            if(attempt.Finish(false).retryable && (!p->_jit || p->_jit->_fail_count < SQ_JIT_TRANSIENT_RETRY_LIMIT))
                return attempt.Finish(false);
            SQJitContext &gctx = sqjit_context(p->_sharedstate);
            if(gctx.threshold >= 100 && p->_jit) {
                bool has_loop = p->_jit->_loop_backedge_count > 0;
                if(!has_loop) {
                    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
                        const SQInstruction &ins = p->_instructions[ip];
                        if((ins.op == _OP_JMP || ins.op == _OP_JZ ||
                            ins.op == _OP_FOREACH || ins.op == _OP_POSTFOREACH) &&
                           ins._arg1 < 0) {
                            has_loop = true;
                            break;
                        }
                    }
                }
                if(!has_loop) {
                    SQInteger general_threshold = gctx.ScaledThreshold(8);
                    if(p->_jit->_hot_count < general_threshold && p->_jit->_feedback) {
                        p->_jit->_feedback->next_compile_hot = general_threshold;
                        return attempt.Finish(false);
                    }
                }
            }
            if(sqjit_llvm_general_compile(p, stack, closure, native))
                return SQJitCompileResult::Success(SQ_JIT_BACKEND_LLVM);
            auto result=sqjit_llvm_object_compile(p,0,p->_ninstructions-1,0,&native->_code,false);
            if(result){native->_requires_vm_frame=true;native->_stack_live_slots=p->_stacksize;native->_stack_storage_slots=p->_stacksize;return result;}
        }
        return attempt.Finish(false);
    } catch(const std::exception &) {
        attempt.Reject(-1, SQ_JIT_REJECT_RESOURCE, "LLVM compiler resource failure");
        return attempt.Finish(false);
    }
}
bool sqjit_backend_loop_find_region(SQFunctionProto *p,SQInteger header,SQInteger *first,SQInteger *last,SQInteger *exit) {
    return sqjit_llvm_object_region(p,header,first,last,exit);
}
SQJitCompileResult sqjit_backend_compile_loop(SQFunctionProto *p,SQObjectPtr *,SQClosure *,
    SQInteger first,SQInteger header,SQInteger last,SQInteger,SQJitProto *jit,SQJitCode *code) {
    return sqjit_llvm_object_compile(p,first,last,header,code?code:(jit?&jit->_first_loop.code:nullptr),true);
}
