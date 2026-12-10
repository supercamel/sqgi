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
SQInteger notify_all_exceptions_off(SQSharedState *ss) {
    return ss && !ss->_notifyallexceptions ? 1 : 0;
}
bool local_closure_body_supported(SQFunctionProto *p) {
    if(!p || p->_bgenerator || p->_varparams || p->_ndefaultparams ||
       p->_ninstructions <= 0 || p->_ninstructions > 128 || p->_stacksize <= 0 ||
       p->_stacksize > SQJitLeafPlan::MAX_SCALAR_SLOTS) return false;
    for(SQInteger oi = 0; oi < p->_noutervalues; ++oi) {
        if(p->_outervalues[oi]._type != otLOCAL || sq_type(p->_outervalues[oi]._src) != OT_INTEGER) return false;
    }
    SQBytecodeAnalysis a;
    if(!a.Build(p->_instructions, p->_ninstructions, p->_stacksize)) return false;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        const auto &i = p->_instructions[ip];
        if(a.facts[ip].target >= p->_ninstructions) return false;
        switch(i.op) {
        case _OP_LINE: case _OP_LOAD: case _OP_DLOAD: case _OP_LOADINT: case _OP_LOADFLOAT:
        case _OP_LOADBOOL: case _OP_LOADNULLS: case _OP_MOVE: case _OP_DMOVE:
        case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD: case _OP_NEG:
        case _OP_BITW: case _OP_BWNOT: case _OP_NOT: case _OP_AND: case _OP_OR:
        case _OP_EQ: case _OP_NE: case _OP_CMP: case _OP_JCMP: case _OP_JZ: case _OP_JMP:
        case _OP_RETURN: case _OP_INCL: case _OP_PINCL:
        case _OP_GETOUTER: case _OP_SETOUTER:
            break;
        default: return false;
        }
        if((i.op == _OP_GETOUTER || i.op == _OP_SETOUTER) && (i._arg1 < 0 || i._arg1 >= p->_noutervalues)) return false;
        if((i.op == _OP_LOAD || i.op == _OP_DLOAD || ((i.op == _OP_EQ || i.op == _OP_NE) && i._arg3)) &&
           (i._arg1 < 0 || i._arg1 >= p->_nliterals)) return false;
        if(i.op == _OP_DLOAD && (i._arg3 < 0 || i._arg3 >= p->_nliterals)) return false;
    }
    return true;
}
bool closure_factory_supported(SQFunctionProto *p) {
    if(!p || p->_bgenerator || p->_varparams || p->_ndefaultparams || p->_noutervalues ||
       p->_ninstructions <= 0 || p->_ninstructions > 64 || p->_stacksize <= 0 ||
       p->_stacksize > SQJitLeafPlan::MAX_SCALAR_SLOTS) return false;
    bool has_closure = false;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        const auto &i = p->_instructions[ip];
        switch(i.op) {
        case _OP_LINE: case _OP_LOAD: case _OP_DLOAD: case _OP_LOADINT: case _OP_LOADFLOAT:
        case _OP_LOADBOOL: case _OP_LOADNULLS: case _OP_MOVE: case _OP_DMOVE:
        case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD: case _OP_NEG:
        case _OP_BITW: case _OP_BWNOT: case _OP_NOT: case _OP_AND: case _OP_OR:
        case _OP_EQ: case _OP_NE: case _OP_CMP: case _OP_JCMP: case _OP_JZ: case _OP_JMP:
        case _OP_RETURN: case _OP_INCL: case _OP_PINCL: case _OP_CLOSE:
            break;
        case _OP_CLOSURE: {
            if(i._arg1 < 0 || i._arg1 >= p->_nfunctions || sq_type(p->_functions[i._arg1]) != OT_FUNCPROTO) return false;
            if(!local_closure_body_supported(_funcproto(p->_functions[i._arg1]))) return false;
            has_closure = true;
            break;
        }
        default: return false;
        }
    }
    return has_closure;
}
bool lower_local_closures(SQFunctionProto *p, SQObjectPtr *entry, SQClosure *closure,
                          std::vector<SQJitScalarBinding> &out_bindings,
                          std::vector<SQInteger> &temporary_writes, SQObjectPtr &out_proto) {
    if(!p || !entry || !closure || closure->_env || sq_type(entry[0]) != OT_TABLE ||
       p->_bgenerator || p->_varparams || p->_ndefaultparams || p->_noutervalues ||
       p->_ninstructions <= 0 || p->_ninstructions > 512 || p->_stacksize <= 0 ||
       p->_stacksize > SQJitLeafPlan::MAX_SCALAR_SLOTS) return false;
    bool has_direct_closure = false, has_factory_call = false;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        const auto &i = p->_instructions[ip];
        if(i.op == _OP_CLOSURE) has_direct_closure = true;
        if(i.op == _OP_PREPCALLK && i._arg2 == 0 && i._arg1 >= 0 && i._arg1 < p->_nliterals &&
           sq_type(p->_literals[i._arg1]) == OT_STRING) {
            SQObjectPtr val;
            if(_table(entry[0])->GetRaw(p->_literals[i._arg1], val) && sq_type(val) == OT_CLOSURE &&
               !_closure(val)->_env && closure_factory_supported(_closure(val)->_function))
                has_factory_call = true;
        }
    }
    if(!has_direct_closure && !has_factory_call) return false;
    SQBytecodeAnalysis analysis;
    if(!analysis.Build(p->_instructions, p->_ninstructions, p->_stacksize)) return false;
    struct LocalClosureDesc {
        SQFunctionProto *proto;
        std::vector<SQInteger> capture_slots;
        SQInteger tag_ip;
    };
    std::vector<LocalClosureDesc> descs;
    std::vector<SQInstruction> code;
    std::vector<SQObjectPtr> literals(p->_literals, p->_literals + p->_nliterals);
    auto add_lit = [&](const SQObjectPtr &v) -> SQInteger {
        for(size_t n = 0; n < literals.size(); ++n)
            if(sq_type(literals[n]) == sq_type(v) && _rawval(literals[n]) == _rawval(v)) return (SQInteger)n;
        literals.push_back(v);
        return (SQInteger)literals.size() - 1;
    };
    // Identify factory calls in p.
    std::vector<SQClosure *> factory_at(p->_ninstructions, nullptr);
    std::vector<SQInteger> factory_prep(p->_ninstructions, -1);
    std::vector<bool> is_factory_prep(p->_ninstructions, false);
    std::vector<SQJitScalarBinding> new_bindings;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        const auto &i = p->_instructions[ip];
        if(i.op != _OP_CALL || i._arg0 == 255) continue;
        SQInteger prep = ip - 1;
        while(prep >= 0) {
            if(analysis.leaders[prep + 1]) { prep = -1; break; }
            if(analysis.facts[prep].writes.test(i._arg1)) break;
            if(analysis.facts[prep].writes.test(i._arg2)) { prep = -1; break; }
            --prep;
        }
        if(prep < 0 || is_factory_prep[prep]) continue;
        const auto &pi = p->_instructions[prep];
        if(pi.op != _OP_PREPCALLK || pi._arg2 != 0 || pi._arg0 != i._arg1 || pi._arg3 != i._arg2 ||
           pi._arg0 == pi._arg3 || pi._arg1 < 0 || pi._arg1 >= p->_nliterals) continue;
        const auto &key = p->_literals[pi._arg1];
        SQObjectPtr val;
        if(sq_type(key) != OT_STRING || !_table(entry[0])->GetRaw(key, val) || sq_type(val) != OT_CLOSURE) continue;
        SQClosure *fc = _closure(val);
        if(fc->_env || fc->_function->_nparameters != i._arg3 || !closure_factory_supported(fc->_function)) continue;
        // Require factory call is not inside a loop (no backward branch spans across ip).
        bool in_loop = false;
        for(SQInteger k = 0; k < p->_ninstructions; ++k) {
            SQInteger t = analysis.facts[k].target;
            if(t >= 0 && t <= ip && k >= ip) { in_loop = true; break; }
        }
        if(in_loop) return false;
        factory_at[ip] = fc;
        factory_prep[ip] = prep;
        is_factory_prep[prep] = true;
        SQJitScalarBinding b; b.key = key; b.target = SQObjectPtr(fc->GetWeakRef(OT_CLOSURE));
        bool dup = false;
        for(const auto &ex : new_bindings) if(sq_type(ex.key) == sq_type(key) && _rawval(ex.key) == _rawval(key)) dup = true;
        if(!dup) new_bindings.push_back(b);
    }
    // Phase 1+2: Lower factory calls and direct _OP_CLOSUREs into integer closure tags (10000 + cid).
    SQInteger slots = p->_stacksize;
    std::vector<SQInteger> offsets(p->_ninstructions);
    struct Fixup { SQInteger at, target; };
    std::vector<Fixup> branches;
    auto remap_op = [&](SQInstruction op, SQInteger base, const std::vector<SQInteger> &lm,
                        const std::vector<SQInteger> *captures) -> SQInstruction {
        switch(op.op) {
        case _OP_LINE: case _OP_JMP: break;
        case _OP_LOAD: op._arg0 += base; op._arg1 = lm[op._arg1]; break;
        case _OP_DLOAD: op._arg0 += base; op._arg2 += base; op._arg1 = lm[op._arg1]; op._arg3 = lm[op._arg3]; break;
        case _OP_LOADINT: case _OP_LOADBOOL: case _OP_LOADFLOAT: case _OP_LOADNULLS: op._arg0 += base; break;
        case _OP_MOVE: case _OP_NEG: case _OP_BWNOT: case _OP_NOT: op._arg0 += base; op._arg1 += base; break;
        case _OP_DMOVE: op._arg0 += base; op._arg1 += base; op._arg2 += base; op._arg3 += base; break;
        case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD: case _OP_BITW: case _OP_CMP:
            op._arg0 += base; op._arg1 += base; op._arg2 += base; break;
        case _OP_INCL: case _OP_PINCL: if(op._arg0 != 255) op._arg0 += base; op._arg1 += base; break;
        case _OP_EQ: case _OP_NE: op._arg0 += base; op._arg2 += base; op._arg1 = op._arg3 ? lm[op._arg1] : op._arg1 + base; break;
        case _OP_JZ: op._arg0 += base; break;
        case _OP_JCMP: case _OP_AND: case _OP_OR: op._arg0 += base; op._arg2 += base; break;
        case _OP_GETOUTER: op = SQInstruction(_OP_MOVE, op._arg0 + base, (*captures)[op._arg1]); break;
        default: break;
        }
        return op;
    };
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        offsets[ip] = (SQInteger)code.size();
        const auto &i = p->_instructions[ip];
        if(is_factory_prep[ip]) { code.push_back(SQInstruction(_OP_LINE)); continue; }
        if(i.op == _OP_CLOSE) { code.push_back(SQInstruction(_OP_LINE)); continue; }
        if(i.op == _OP_CLOSURE) {
            for(SQInteger k = 0; k < p->_ninstructions; ++k) {
                SQInteger t = analysis.facts[k].target;
                if(t >= 0 && t <= ip && k >= ip) return false;
            }
            if(i._arg1 < 0 || i._arg1 >= p->_nfunctions || sq_type(p->_functions[i._arg1]) != OT_FUNCPROTO) return false;
            SQFunctionProto *cp = _funcproto(p->_functions[i._arg1]);
            if(!local_closure_body_supported(cp) || descs.size() >= 16) return false;
            LocalClosureDesc d; d.proto = cp; d.tag_ip = (SQInteger)code.size();
            for(SQInteger oi = 0; oi < cp->_noutervalues; ++oi) d.capture_slots.push_back(_integer(cp->_outervalues[oi]._src));
            SQInteger cid = (SQInteger)descs.size();
            descs.push_back(std::move(d));
            code.push_back(SQInstruction(_OP_LOADINT, i._arg0, 10000 + cid));
            continue;
        }
        if(factory_at[ip]) {
            SQFunctionProto *fp = factory_at[ip]->_function;
            SQInteger base = slots;
            slots += fp->_stacksize;
            if(slots > SQJitLeafPlan::MAX_SCALAR_SLOTS) return false;
            std::vector<SQInteger> lm(fp->_nliterals);
            for(SQInteger n = 0; n < fp->_nliterals; ++n) lm[n] = add_lit(fp->_literals[n]);
            for(SQInteger n = 1; n < i._arg3; ++n) code.push_back(SQInstruction(_OP_MOVE, base + n, i._arg2 + n));
            std::vector<SQInteger> fo(fp->_ninstructions);
            std::vector<Fixup> fb;
            std::vector<SQInteger> rets;
            for(SQInteger at = 0; at < fp->_ninstructions; ++at) {
                fo[at] = (SQInteger)code.size();
                const auto &op = fp->_instructions[at];
                if(op.op == _OP_CLOSE) { code.push_back(SQInstruction(_OP_LINE)); continue; }
                if(op.op == _OP_CLOSURE) {
                    SQFunctionProto *cp = _funcproto(fp->_functions[op._arg1]);
                    if(descs.size() >= 16) return false;
                    LocalClosureDesc d; d.proto = cp; d.tag_ip = (SQInteger)code.size();
                    for(SQInteger oi = 0; oi < cp->_noutervalues; ++oi) d.capture_slots.push_back(base + _integer(cp->_outervalues[oi]._src));
                    SQInteger cid = (SQInteger)descs.size();
                    descs.push_back(std::move(d));
                    code.push_back(SQInstruction(_OP_LOADINT, base + op._arg0, 10000 + cid));
                    continue;
                }
                if(op.op == _OP_RETURN) {
                    if(op._arg0 == 255) {
                        bool targeted = false;
                        for(SQInteger k = 0; k < fp->_ninstructions; ++k) {
                            SQInteger t;
                            if(sq_bytecode_branch_target(fp->_instructions[k], k, t) && t == at) { targeted = true; break; }
                        }
                        if(at > 0 && fp->_instructions[at - 1].op == _OP_RETURN && !targeted) {
                            code.push_back(SQInstruction(_OP_LINE));
                            continue;
                        }
                        return false;
                    }
                    code.push_back(SQInstruction(_OP_MOVE, i._arg0, base + op._arg1));
                    rets.push_back((SQInteger)code.size());
                    code.push_back(SQInstruction(_OP_JMP));
                    continue;
                }
                if(op.op == _OP_DLOAD && lm[op._arg3] > 255) return false;
                SQInteger t;
                if(sq_bytecode_branch_target(op, at, t)) fb.push_back({(SQInteger)code.size(), t});
                code.push_back(remap_op(op, base, lm, nullptr));
            }
            for(const auto &br : fb) code[br.at]._arg1 = fo[br.target] - br.at - 1;
            for(SQInteger r : rets) {
                bool only_lines = true;
                for(SQInteger k = r + 1; k < (SQInteger)code.size(); ++k)
                    if(code[k].op != _OP_LINE) { only_lines = false; break; }
                if(only_lines) code[r] = SQInstruction(_OP_LINE);
                else code[r]._arg1 = (SQInteger)code.size() - r - 1;
            }
            continue;
        }
        if(analysis.facts[ip].target >= 0) branches.push_back({(SQInteger)code.size(), analysis.facts[ip].target});
        code.push_back(i);
    }
    if(descs.empty()) return false;
    for(const auto &br : branches) code[br.at]._arg1 = offsets[br.target] - br.at - 1;
    // Phase 3: Infer closure-tag bitmasks across registers & local arrays.
    SQBytecodeAnalysis a2;
    if(!a2.Build(code.data(), (SQInteger)code.size(), slots)) return false;
    SQInteger nins = (SQInteger)code.size();
    std::vector<SQInteger> tag_cid(nins, -1), arr_id(nins, -1);
    SQInteger num_arrs = 0;
    for(size_t cid = 0; cid < descs.size(); ++cid) tag_cid[descs[cid].tag_ip] = (SQInteger)cid;
    for(SQInteger ip = 0; ip < nins; ++ip) {
        if(code[ip].op == _OP_NEWOBJ && code[ip]._arg3 == NOT_ARRAY) {
            if(num_arrs >= 16) return false;
            arr_id[ip] = num_arrs++;
        }
    }
    std::vector<std::vector<uint32_t>> cmask(nins), amask(nins);
    std::vector<uint32_t> arr_elem_cmask(num_arrs, 0);
    cmask[0].assign(slots, 0); amask[0].assign(slots, 0);
    bool changed = true;
    for(unsigned visits = 0; changed && visits < 256; ++visits) {
        changed = false;
        for(SQInteger ip = 0; ip < nins; ++ip) {
            if(cmask[ip].empty()) continue;
            const auto &i = code[ip];
            auto oc = cmask[ip], oa = amask[ip];
            for(SQInteger r = 0; r < slots; ++r) if(a2.facts[ip].writes.test(r)) { oc[r] = 0; oa[r] = 0; }
            if(tag_cid[ip] >= 0) oc[i._arg0] = 1u << tag_cid[ip];
            else if(arr_id[ip] >= 0) oa[i._arg0] = 1u << arr_id[ip];
            else if(i.op == _OP_MOVE || i.op == _OP_DMOVE) {
                oc[i._arg0] = cmask[ip][i._arg1]; oa[i._arg0] = amask[ip][i._arg1];
                if(i.op == _OP_DMOVE) {
                    oc[i._arg2] = (i._arg3 == i._arg0) ? oc[i._arg0] : cmask[ip][i._arg3];
                    oa[i._arg2] = (i._arg3 == i._arg0) ? oa[i._arg0] : amask[ip][i._arg3];
                }
            } else if(i.op == _OP_APPENDARRAY && i._arg2 == AAT_STACK) {
                for(SQInteger a = 0; a < num_arrs; ++a) if(amask[ip][i._arg0] & (1u << a)) {
                    uint32_t nv = arr_elem_cmask[a] | cmask[ip][i._arg1];
                    if(nv != arr_elem_cmask[a]) { arr_elem_cmask[a] = nv; changed = true; }
                }
            } else if(i.op == _OP_GET || i.op == _OP_GETK || i.op == _OP_PREPCALL) {
                SQInteger recv = (i.op == _OP_GET) ? i._arg1 : i._arg2;
                uint32_t v = 0;
                for(SQInteger a = 0; a < num_arrs; ++a) if(amask[ip][recv] & (1u << a)) v |= arr_elem_cmask[a];
                oc[i._arg0] = v;
                if(i.op == _OP_PREPCALL) oa[i._arg3] = amask[ip][recv];
            }
            auto mrg = [&](SQInteger dest) {
                if(dest < 0 || dest >= nins) return;
                if(cmask[dest].empty()) { cmask[dest] = oc; amask[dest] = oa; changed = true; return; }
                for(SQInteger r = 0; r < slots; ++r) {
                    uint32_t nc = cmask[dest][r] | oc[r], na = amask[dest][r] | oa[r];
                    if(nc != cmask[dest][r] || na != amask[dest][r]) { cmask[dest][r] = nc; amask[dest][r] = na; changed = true; }
                }
            };
            if(a2.facts[ip].fallthrough) mrg(ip + 1);
            if(a2.facts[ip].target >= 0) mrg(a2.facts[ip].target);
        }
    }
    // Validate no closure tag escapes into return/arithmetic and collect closure call sites.
    std::vector<SQInteger> call_this_prep(nins, -1);
    std::vector<SQInstruction> prep_repl(nins, SQInstruction(_OP_LINE));
    std::vector<bool> is_this_prep(nins, false);
    bool any_closure_call = false;
    for(SQInteger ip = 0; ip < nins; ++ip) {
        if(cmask[ip].empty()) continue;
        const auto &i = code[ip];
        if(i.op == _OP_CALL || i.op == _OP_TAILCALL) {
            uint32_t m = cmask[ip][i._arg1];
            if(!m) return false;
            for(size_t cid = 0; cid < descs.size(); ++cid)
                if((m & (1u << cid)) && descs[cid].proto->_nparameters != i._arg3) return false;
            // Find the MOVE/DMOVE/LOADNULLS that populated i._arg2 (this = root).
            SQInteger rprep = ip - 1;
            while(rprep >= 0) {
                if(a2.leaders[rprep + 1]) return false;
                if(a2.facts[rprep].writes.test(i._arg2)) break;
                --rprep;
            }
            if(rprep < 0 || is_this_prep[rprep]) return false;
            const auto &rp = code[rprep];
            if((rp.op == _OP_MOVE && rp._arg0 == i._arg2 && (rp._arg1 == 0 || amask[rprep][rp._arg1])) ||
               (rp.op == _OP_LOADNULLS && rp._arg0 == i._arg2 && rp._arg1 == 1)) {
                prep_repl[rprep] = SQInstruction(_OP_LINE);
            } else if(rp.op == _OP_DMOVE && rp._arg0 == i._arg2 && (rp._arg1 == 0 || amask[rprep][rp._arg1]) && rp._arg2 != rp._arg0) {
                prep_repl[rprep] = SQInstruction(_OP_MOVE, rp._arg2, rp._arg3);
            } else if(rp.op == _OP_DMOVE && rp._arg2 == i._arg2 && (rp._arg3 == 0 || amask[rprep][rp._arg3]) && rp._arg0 != rp._arg2) {
                prep_repl[rprep] = SQInstruction(_OP_MOVE, rp._arg0, rp._arg1);
            } else if(rp.op == _OP_PREPCALL && rp._arg0 == i._arg1 && rp._arg3 == i._arg2 && amask[rprep][rp._arg2]) {
                prep_repl[rprep] = SQInstruction(_OP_GET, rp._arg0, rp._arg2, rp._arg1);
            } else return false;
            call_this_prep[ip] = rprep;
            is_this_prep[rprep] = true;
            any_closure_call = true;
            continue;
        }
        // Check closure tags are not read by forbidden ops.
        for(SQInteger r = 0; r < slots; ++r) {
            if(!a2.facts[ip].reads.test(r) || !cmask[ip][r]) continue;
            if(i.op != _OP_MOVE && i.op != _OP_DMOVE && i.op != _OP_APPENDARRAY) return false;
        }
    }
    if(!any_closure_call) return false;
    // Phase 4: Inline all closure calls (single-arm direct or multi-arm dispatch on tag).
    std::vector<SQInstruction> out_code;
    std::vector<SQInteger> out_off(nins);
    std::vector<Fixup> out_br;
    SQInteger final_slots = slots;
    for(SQInteger ip = 0; ip < nins; ++ip) {
        out_off[ip] = (SQInteger)out_code.size();
        const auto &i = code[ip];
        if(is_this_prep[ip]) { out_code.push_back(prep_repl[ip]); continue; }
        if(i.op != _OP_CALL && i.op != _OP_TAILCALL) {
            if(a2.facts[ip].target >= 0) out_br.push_back({(SQInteger)out_code.size(), a2.facts[ip].target});
            out_code.push_back(i);
            continue;
        }
        uint32_t m = cmask[ip][i._arg1];
        std::vector<SQInteger> cids;
        for(size_t cid = 0; cid < descs.size(); ++cid) if(m & (1u << cid)) cids.push_back((SQInteger)cid);
        SQSlotSet busy = a2.live_in[ip] | a2.facts[ip].reads | a2.facts[ip].writes;
        for(const auto &d : descs) for(auto cap : d.capture_slots) busy.set(cap);
        SQInteger max_stack = 0;
        for(auto cid : cids) max_stack = std::max<SQInteger>(max_stack, descs[cid].proto->_stacksize);
        SQInteger extent = max_stack + 2; // +tmp_tag, +cmp_reg
        SQInteger base = p->_nparameters;
        for(;; ++base) {
            if(base + extent > SQJitLeafPlan::MAX_SCALAR_SLOTS) return false;
            bool avail = true;
            for(SQInteger k = 0; k < extent; ++k) if(busy.test(base + k)) { avail = false; break; }
            if(avail) break;
        }
        final_slots = std::max<SQInteger>(final_slots, base + extent);
        SQInteger tmp_tag = base + max_stack, cmp_reg = tmp_tag + 1;
        SQInteger res_reg = (i.op == _OP_TAILCALL) ? tmp_tag : (SQInteger)i._arg0;
        std::vector<SQInteger> done_jumps;
        for(size_t ai = 0; ai < cids.size(); ++ai) {
            SQInteger cid = cids[ai];
            const auto &d = descs[cid];
            SQInteger jz_at = -1;
            if(ai + 1 < cids.size()) {
                out_code.push_back(SQInstruction(_OP_LOADINT, tmp_tag, 10000 + cid));
                out_code.push_back(SQInstruction(_OP_EQ, cmp_reg, tmp_tag, i._arg1, 0));
                jz_at = (SQInteger)out_code.size();
                out_code.push_back(SQInstruction(_OP_JZ, cmp_reg, 0));
            }
            for(SQInteger n = 1; n < i._arg3; ++n) out_code.push_back(SQInstruction(_OP_MOVE, base + n, i._arg2 + n));
            std::vector<SQInteger> lm(d.proto->_nliterals);
            for(SQInteger n = 0; n < d.proto->_nliterals; ++n) lm[n] = add_lit(d.proto->_literals[n]);
            std::vector<SQInteger> bo(d.proto->_ninstructions);
            std::vector<Fixup> bb;
            for(SQInteger at = 0; at < d.proto->_ninstructions; ++at) {
                bo[at] = (SQInteger)out_code.size();
                const auto &op = d.proto->_instructions[at];
                if(op.op == _OP_RETURN) {
                    if(op._arg0 == 255) {
                        bool targeted = false;
                        for(SQInteger k = 0; k < d.proto->_ninstructions; ++k) {
                            SQInteger t;
                            if(sq_bytecode_branch_target(d.proto->_instructions[k], k, t) && t == at) { targeted = true; break; }
                        }
                        if(at > 0 && d.proto->_instructions[at - 1].op == _OP_RETURN && !targeted) {
                            out_code.push_back(SQInstruction(_OP_LINE));
                            continue;
                        }
                        if(res_reg != 255) return false;
                    } else if(res_reg != 255) {
                        out_code.push_back(SQInstruction(_OP_MOVE, res_reg, base + op._arg1));
                    }
                    done_jumps.push_back((SQInteger)out_code.size());
                    out_code.push_back(SQInstruction(_OP_JMP));
                    continue;
                }
                if(op.op == _OP_SETOUTER) {
                    out_code.push_back(SQInstruction(_OP_MOVE, d.capture_slots[op._arg1], base + op._arg2));
                    if(op._arg0 != 255) out_code.push_back(SQInstruction(_OP_MOVE, base + op._arg0, base + op._arg2));
                    continue;
                }
                if(op.op == _OP_DLOAD && lm[op._arg3] > 255) return false;
                SQInteger t;
                if(sq_bytecode_branch_target(op, at, t)) bb.push_back({(SQInteger)out_code.size(), t});
                out_code.push_back(remap_op(op, base, lm, &d.capture_slots));
            }
            for(const auto &br : bb) out_code[br.at]._arg1 = bo[br.target] - br.at - 1;
            if(jz_at >= 0) out_code[jz_at]._arg1 = (SQInteger)out_code.size() - jz_at - 1;
        }
        for(SQInteger dj : done_jumps) {
            out_code[dj]._arg1 = (SQInteger)out_code.size() - dj - 1;
            if(out_code[dj]._arg1 == 0) out_code[dj] = SQInstruction(_OP_LINE);
        }
        if(i.op == _OP_TAILCALL) out_code.push_back(SQInstruction(_OP_RETURN, 1, res_reg));
        if(out_code.size() > 2048) return false;
    }
    for(const auto &br : out_br) out_code[br.at]._arg1 = out_off[br.target] - br.at - 1;
    std::vector<SQInteger> touches;
    for(auto ip : temporary_writes) {
        if(ip < 0 || ip >= p->_ninstructions) return false;
        touches.push_back(out_off[offsets[ip]]);
    }
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip)
        if(is_factory_prep[ip]) touches.push_back(out_off[offsets[ip]]);
    auto result = SQFunctionProto::Create(p->_sharedstate, out_code.size(), literals.size(), p->_nparameters,
        0, 0, 0, 0, 0);
    if(!result) return false;
    result->_stacksize = final_slots; result->_bgenerator = false; result->_varparams = 0;
    result->_name = p->_name; result->_sourcename = p->_sourcename;
    std::copy(out_code.begin(), out_code.end(), result->_instructions);
    std::copy(literals.begin(), literals.end(), result->_literals);
    out_proto = SQObjectPtr(result);
    temporary_writes = std::move(touches);
    for(const auto &nb : new_bindings) {
        bool dup = false;
        for(const auto &ex : out_bindings) if(sq_type(ex.key) == sq_type(nb.key) && _rawval(ex.key) == _rawval(nb.key)) dup = true;
        if(!dup) out_bindings.push_back(nb);
    }
    return true;
}
bool lower_static_traps(SQFunctionProto *p, std::vector<SQInteger> &temporary_writes,
                        SQObjectPtr &out_proto, bool &has_throws) {
    has_throws = false;
    if(!p || p->_ninstructions <= 0 || p->_ninstructions > 4096) return false;
    bool has_trap_op = false;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        auto op = p->_instructions[ip].op;
        if(op == _OP_PUSHTRAP || op == _OP_POPTRAP || op == _OP_THROW) { has_trap_op = true; break; }
    }
    if(!has_trap_op) return false;
    SQBytecodeAnalysis analysis;
    if(!analysis.Build(p->_instructions, p->_ninstructions, p->_stacksize)) return false;
    using Trap = std::pair<SQInteger, SQInteger>; // (catch_reg, handler_ip)
    using Stack = std::vector<Trap>;
    std::vector<Stack> stacks(p->_ninstructions);
    std::vector<bool> visited(p->_ninstructions, false);
    std::vector<SQInteger> worklist;
    visited[0] = true;
    worklist.push_back(0);
    auto visit_edge = [&](SQInteger dest, const Stack &st) -> bool {
        if(dest < 0 || dest >= p->_ninstructions) return false;
        if(!visited[dest]) {
            visited[dest] = true;
            stacks[dest] = st;
            worklist.push_back(dest);
            return true;
        }
        return stacks[dest] == st;
    };
    while(!worklist.empty()) {
        SQInteger ip = worklist.back(); worklist.pop_back();
        const auto &i = p->_instructions[ip];
        const auto &f = analysis.facts[ip];
        Stack st = stacks[ip];
        if(i.op == _OP_PUSHTRAP) {
            if(f.target < 0 || f.target >= p->_ninstructions || st.size() >= 16) return false;
            st.push_back({i._arg0, f.target});
            if(!visit_edge(ip + 1, st)) return false;
        } else if(i.op == _OP_POPTRAP) {
            if(i._arg0 < 0 || st.size() < (size_t)i._arg0) return false;
            st.resize(st.size() - (size_t)i._arg0);
            if(!visit_edge(ip + 1, st)) return false;
        } else if(i.op == _OP_THROW) {
            if(st.empty()) return false;
            has_throws = true;
            SQInteger handler = st.back().second;
            st.pop_back();
            if(!visit_edge(handler, st)) return false;
        } else {
            if(f.fallthrough && !visit_edge(ip + 1, st)) return false;
            if(f.target >= 0 && !visit_edge(f.target, st)) return false;
        }
    }
    std::vector<SQInstruction> code;
    std::vector<SQInteger> offsets(p->_ninstructions);
    struct Fixup { SQInteger at, target; };
    std::vector<Fixup> branches;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        offsets[ip] = (SQInteger)code.size();
        const auto &i = p->_instructions[ip];
        if(!visited[ip] || i.op == _OP_PUSHTRAP || i.op == _OP_POPTRAP) {
            code.push_back(SQInstruction(_OP_LINE));
            continue;
        }
        if(i.op == _OP_THROW) {
            const auto &top = stacks[ip].back();
            if(analysis.live_in[top.second].test(top.first))
                code.push_back(SQInstruction(_OP_MOVE, top.first, i._arg0));
            branches.push_back({(SQInteger)code.size(), top.second});
            code.push_back(SQInstruction(_OP_JMP));
            continue;
        }
        if(analysis.facts[ip].target >= 0) branches.push_back({(SQInteger)code.size(), analysis.facts[ip].target});
        code.push_back(i);
    }
    for(const auto &br : branches) code[br.at]._arg1 = offsets[br.target] - br.at - 1;
    std::vector<SQInteger> touches;
    for(auto ip : temporary_writes) {
        if(ip < 0 || ip >= p->_ninstructions) return false;
        touches.push_back(offsets[ip]);
    }
    auto result = SQFunctionProto::Create(p->_sharedstate, code.size(), p->_nliterals, p->_nparameters,
        0, p->_noutervalues, 0, 0, 0);
    if(!result) return false;
    result->_stacksize = p->_stacksize; result->_bgenerator = false; result->_varparams = 0;
    result->_name = p->_name; result->_sourcename = p->_sourcename;
    std::copy(code.begin(), code.end(), result->_instructions);
    std::copy(p->_literals, p->_literals + p->_nliterals, result->_literals);
    out_proto = SQObjectPtr(result);
    temporary_writes = std::move(touches);
    return true;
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
SQInteger graph_lengths_match(SQSharedState *ss,SQInteger flags) {
    if(flags&1){
        const auto *slot=_table(ss->_string_default_delegate)->GetRawSlot(ss->_array_len_key);
        if(!slot)return 0;
        const SQObject &value=sq_type(*slot)==OT_WEAKREF?_weakref(*slot)->_obj:static_cast<const SQObject &>(*slot);
        if(sq_type(value)!=OT_NATIVECLOSURE || !sq_nativeclosure_is_default_len(_nativeclosure(value)))return 0;
    }
    if((flags&2) && (sq_type(ss->_array_len_closure)!=OT_NATIVECLOSURE ||
        !sq_nativeclosure_is_default_len(_nativeclosure(ss->_array_len_closure))))return 0;
    if(flags&4){
        SQObjectPtr val;
        if(sq_type(ss->_table_default_delegate)!=OT_TABLE ||
           !_table(ss->_table_default_delegate)->GetStr(_SC("setdelegate"),11,val) ||
           sq_type(val)!=OT_NATIVECLOSURE || _nativeclosure(val)->_env ||
           !sq_nativeclosure_is_table_setdelegate(_nativeclosure(val)))return 0;
    }
    return 1;
}
SQInteger numeric_bindings_match(Artifact *artifact,SQObjectPtr *stack,SQClosure *closure) {
    for(const auto &binding:artifact->numeric_bindings){
        if(binding.kind==0){if(sqjit_number_conversion_guard(closure,&binding.key)!=SQ_JIT_NATIVE_RETURNED)return 0;}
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
void ensure_llvm_initialized() {
    static std::once_flag initialized;
    std::call_once(initialized, [] {
        unsigned major, minor, patch; LLVMGetVersion(&major, &minor, &patch);
        if(major != 18 || LLVMInitializeNativeTarget() || LLVMInitializeNativeAsmPrinter())
            throw std::runtime_error("LLVM 18 native target unavailable");
    });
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
       lower_local_closures(p, stack, closure, inlining.bindings, temporary_writes, closure_lowered)) {
        p = _funcproto(closure_lowered);
    }
    SQObjectPtr trap_lowered;
    bool has_lowered_throws = false;
    if(lower_static_traps(p, temporary_writes, trap_lowered, has_lowered_throws)) {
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
           compile_arena_objects(post_inline_proto, stack, closure, native, attempt)) {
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
    ensure_llvm_initialized();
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
    if(has_lowered_throws) {
        auto ex_ok = helper_call((uintptr_t)&notify_all_exceptions_off, word, {LLVMConstIntToPtr(integer((uintptr_t)p->_sharedstate), pointer)});
        guard(LLVMBuildICmp(b, LLVMIntNE, ex_ok, integer(0), "notify_all_exceptions_off"));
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
        auto target=LLVMConstIntToPtr(integer((uintptr_t)&graph_lengths_match),pointer);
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
            // ObjCmp first compares raw bits for equal tags; otherwise it
            // returns -1 for ordered less-than and +1 for everything else.
            // Thus opposite signed zeros and NaN payloads must not be lowered
            // as ordinary IEEE <=/>=. Mixed numeric tags use numeric equality.
            auto equal = left_kind == right_kind ? LLVMBuildICmp(b, LLVMIntEQ, left, right, "same_bits") :
                LLVMBuildFCmp(b, LLVMRealOEQ, a, z, "numeric_equal");
            auto less = LLVMBuildAnd(b, LLVMBuildNot(b, equal, "different"),
                LLVMBuildFCmp(b, LLVMRealOLT, a, z, "ordered_less"), "less");
            if(op == CMP_L) return less;
            if(op == CMP_LE) return LLVMBuildOr(b, equal, less, "less_equal");
            if(op == CMP_GE) return LLVMBuildNot(b, less, "greater_equal");
            return LLVMBuildNot(b, LLVMBuildOr(b, equal, less, "less_equal"), "greater");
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
                guard(LLVMBuildICmp(b, LLVMIntULT, right, integer(64), "shift_range"));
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
                    SQInteger general_threshold = gctx.threshold * 8;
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
    return sqjit_llvm_object_compile(p,first,last,header,code?code:(jit?&jit->_loop_code:nullptr),true);
}
