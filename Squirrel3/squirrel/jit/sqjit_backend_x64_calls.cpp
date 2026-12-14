#include "sqpcheader.h"
#include <stdint.h>
#include <errno.h>
#include <fenv.h>
#include <math.h>
#include <xmmintrin.h>
#include <stddef.h>
#include <string.h>
#include "sqvm.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqtable.h"
#include "sqstring.h"
#include "sqbytecode.h"
#include "sqjit_backend.h"
#include "sqjit_context.h"
#include "sqjit_backend_x64_calls.h"
#include "sqjit_code.h"
#include "sqjit_backend_x64_leaf.h"
#include "sqjit_member_plan.h"
#include "sqjit_virtual_array.h"
#include "sqjit_write_log.h"

static bool is_length_key(const SQObjectPtr &key)
{
    return sq_type(key) == OT_STRING && _string(key)->_len == 3 &&
        scstrcmp(_stringval(key), _SC("len")) == 0;
}

SQJitX64Calls::SQJitX64Calls(SQFunctionProto *proto, SQObjectPtr *entry, SQJitNativeCodeBuffer &buf, std::vector<SQObjectPtr> &dependencies,
    SQJitSlotState *slots, SQInteger closure_slot, bool loop, Ensure ensure_int,
    Ensure ensure_float, std::function<bool()> guard, SQInteger leaf_scratch_slots, SQInteger closure_parameter)
    : _leaf_scratch_slots(leaf_scratch_slots), _inlined_instructions(0),
      _closure_parameter(closure_parameter),
      _hoisted_conversion(false), _hoisted_string_length(false), _stable_heap(false), _proto(proto), _entry(entry), _buf(buf), _dependencies(dependencies), _slots(slots), _closure_slot(closure_slot),
      _loop(loop), _analysis(NULL), _ensure_int(ensure_int), _ensure_float(ensure_float), _guard(guard)
{
}

static bool invariant_callback(SQFunctionProto *proto, const SQBytecodeAnalysis &analysis, SQInteger first,
    SQInteger last, SQInteger param)
{
    // A private capture snapshot remains current while this region executes
    // only scalar operations and calls the same read-only, bounded leaf.
    for(SQInteger ip = first; ip <= last; ++ip) {
        const SQInstruction &i = proto->_instructions[ip];
        if(analysis.facts[ip].writes.test(param)) return false;
        if(i.op == _OP_CALL || i.op == _OP_TAILCALL) {
            if(i._arg1 != param) return false;
        }
        else if(!sqjit_native_scalar_opcode((SQOpcode)i.op) && i.op != _OP_RETURN &&
            i.op != _OP_JCMP && i.op != _OP_JMP && i.op != _OP_JZ && i.op != _OP_AND && i.op != _OP_OR)
            return false;
    }
    return true;
}

// Calling a function stored in an array supplies that array as 'this'.
// A string lookup on it tries the default delegate before the closure root.
// Only an unshadowed, direct root binding to a receiver-free leaf is pure.
static SQFunctionProto *array_root_leaf(SQClosure *caller, const SQObjectPtr &key)
{
    if(!caller || !caller->_root || sq_type(caller->_root->_obj) != OT_TABLE ||
       sq_type(key) != OT_STRING) return nullptr;
    auto *ss = _opt_ss(caller);
    SQObjectPtr value;
    if(_string(key) == _string(ss->_array_len_key) || _string(key) == _string(ss->_array_push_key) ||
       _string(key) == _string(ss->_array_append_key) ||
       _table(ss->_array_default_delegate)->GetRaw(key,value) ||
       !_table(caller->_root->_obj)->GetRaw(key,value) || sq_type(value) != OT_CLOSURE ||
       _closure(value)->_env) return nullptr;
    return _closure(value)->_function;
}

static SQInteger array_root_guard(SQObjectPtr *stack, SQClosure *caller, const SQObjectPtr *key, SQWeakRef *expected)
{
    return stack && sq_type(stack[0]) == OT_ARRAY && sq_type(expected->_obj) == OT_FUNCPROTO &&
        array_root_leaf(caller,*key) == _funcproto(expected->_obj)
        ? SQ_JIT_NATIVE_RETURNED : SQ_JIT_NATIVE_GUARD_FAILED;
}

SQInteger SQJitX64Calls::LeafScratchSlots(SQFunctionProto *proto, SQObjectPtr *entry,
    const SQBytecodeAnalysis &analysis, SQInteger first, SQInteger last, SQInteger &closure_parameter, SQClosure *caller)
{
    closure_parameter = -1;
    for(SQInteger ip = first; ip <= last; ++ip) {
        const SQInstruction &i = proto->_instructions[ip];
        if((i.op == _OP_CALL || i.op == _OP_TAILCALL) && i._arg1 > 0 && i._arg1 < proto->_nparameters &&
            sq_type(entry[i._arg1]) == OT_CLOSURE) {
            SQClosure *c = _closure(entry[i._arg1]);
            if(!c->_env && SQJitLeafPlan::Eligible(c->_function, false, true) &&
                invariant_callback(proto, analysis, first, last, i._arg1)) {
                closure_parameter = i._arg1;
                return SQJitLeafPlan::MAX_SLOTS + 2 + c->_function->_noutervalues;
            }
        }
        if(i.op != _OP_PREPCALLK || i._arg1 < 0 || i._arg1 >= proto->_nliterals) continue;
        if(i._arg2 == 0 && sq_type(entry[0]) == OT_ARRAY &&
           SQJitLeafPlan::Eligible(array_root_leaf(caller,proto->_literals[i._arg1])))
            return SQJitLeafPlan::MAX_SLOTS + 2;
        if(sq_type(entry[i._arg2]) != OT_TABLE) continue;
        SQObjectPtr value;
        if(_table(entry[i._arg2])->Get(proto->_literals[i._arg1], value) &&
            sq_type(value) == OT_CLOSURE && !_closure(value)->_env &&
            SQJitLeafPlan::Eligible(_closure(value)->_function)) return SQJitLeafPlan::MAX_SLOTS + 2;
    }
    return 0;
}

static SQJitSlotKind capture_kind(const SQObjectPtr &outer)
{
    if(sq_type(outer) != OT_OUTER || !_outer(outer) || _outer(outer)->_valptr != &_outer(outer)->_value)
        return SQ_JIT_SLOT_UNKNOWN;
    switch(sq_type(_outer(outer)->_value)) {
    case OT_INTEGER: return SQ_JIT_SLOT_INT;
    case OT_FLOAT: return SQ_JIT_SLOT_FLOAT;
    case OT_BOOL: return SQ_JIT_SLOT_BOOL;
    default: return SQ_JIT_SLOT_UNKNOWN;
    }
}

static SQInteger load_callback_captures(SQObjectPtr *stack, SQInteger parameter, SQWeakRef *expected,
    SQInteger *captures, SQUnsignedInteger kinds)
{
    if(sq_type(expected->_obj) != OT_FUNCPROTO || sq_type(stack[parameter]) != OT_CLOSURE) return 0;
    SQClosure *c = _closure(stack[parameter]);
    if(c->_env || c->_function != _funcproto(expected->_obj)) return 0;
    for(SQInteger n = 0; n < c->_function->_noutervalues; ++n, kinds >>= 4) {
        const SQObjectPtr &outer = c->_outervalues[n];
        // An open cell can point at a local the native caller is changing.
        if(capture_kind(outer) != (SQJitSlotKind)(kinds & 15)) return 0;
        memcpy(&captures[n], &_outer(outer)->_value._unVal, sizeof(SQInteger));
    }
    return SQ_JIT_NATIVE_RETURNED;
}

bool SQJitX64Calls::HoistClosureParameter()
{
    SQClosure *c = _closure(_entry[_closure_parameter]);
    SQUnsignedInteger kinds = 0;
    for(SQInteger n = 0; n < c->_function->_noutervalues; ++n) {
        SQJitSlotKind kind = capture_kind(c->_outervalues[n]);
        if(kind == SQ_JIT_SLOT_UNKNOWN) return false;
        _capture_kinds.push_back(kind);
        kinds |= (SQUnsignedInteger)kind << (4 * n);
    }
    // Frame slots grow down. The helper writes upward from the deepest slot.
    return sqjit_native_emit_mov_rdi_r13(&_buf) &&
        sqjit_native_emit_mov_rsi_i64(&_buf, _closure_parameter) &&
        sqjit_native_emit_mov_rdx_i64(&_buf, (SQInteger)(intptr_t)sqjit_keep_weak_reference(_dependencies, c->_function->GetWeakRef(OT_FUNCPROTO))) &&
        sqjit_native_emit_lea_rcx_mem(&_buf, _closure_slot + 3 + _leaf_scratch_slots) &&
        sqjit_native_emit_mov_r8_i64(&_buf, kinds) &&
        sqjit_native_emit_mov_rax_ptr(&_buf, (const void *)load_callback_captures) &&
        sqjit_native_emit_call_rax(&_buf) && GuardResult();
}

static SQInteger leaf_guard(SQObjectPtr *stack, SQInteger base, const SQObjectPtr *key, SQWeakRef *expected)
{
    if(!stack || base < 0 || !key || !expected || sq_type(expected->_obj) != OT_FUNCPROTO ||
        sq_type(stack[base]) != OT_TABLE) return SQ_JIT_NATIVE_GUARD_FAILED;
    SQObjectPtr value;
    if(!_table(stack[base])->Get(*key, value) || sq_type(value) != OT_CLOSURE) return SQ_JIT_NATIVE_GUARD_FAILED;
    SQClosure *closure = _closure(value);
    return !closure->_env && closure->_function == _funcproto(expected->_obj) ?
        SQ_JIT_NATIVE_RETURNED : SQ_JIT_NATIVE_GUARD_FAILED;
}

bool SQJitX64Calls::LeafGuard(SQInteger base, SQInteger literal, SQWeakRef *prototype)
{
    return sqjit_native_emit_mov_rdi_r13(&_buf) &&
        sqjit_native_emit_mov_rsi_i64(&_buf, base) &&
        sqjit_native_emit_mov_rdx_i64(&_buf, (SQInteger)(intptr_t)&_proto->_literals[literal]) &&
        sqjit_native_emit_mov_rcx_imm64(&_buf, (SQInteger)(intptr_t)prototype) &&
        sqjit_native_emit_mov_rax_ptr(&_buf, (const void *)leaf_guard) &&
        sqjit_native_emit_call_rax(&_buf) && GuardResult();
}

bool SQJitX64Calls::MathGuard(SQInteger base, SQInteger literal, const SQNativeMathSpec *spec, SQInteger ip)
{
    // Replacing an old class cache owner can run a release hook. When a
    // delegate guard is hoisted, use an uncached lookup to keep this call pure.
    SQMemberCache *cache = NULL;
    if(ip >= 0 && !_stable_heap && !_hoisted_conversion && !_hoisted_string_length &&
        _proto->_instructions[ip].op == _OP_PREPCALLK) cache = _proto->MemberCacheAt(ip);
    return sqjit_native_emit_mov_rdi_r13(&_buf) &&
        sqjit_native_emit_mov_rsi_i64(&_buf, base) &&
        sqjit_native_emit_mov_rdx_i64(&_buf, (SQInteger)(intptr_t)&_proto->_literals[literal]) &&
        sqjit_native_emit_mov_rcx_imm64(&_buf, spec->kind) &&
        sqjit_native_emit_mov_r8_i64(&_buf, (SQInteger)(intptr_t)cache) &&
        sqjit_native_emit_mov_rax_ptr(&_buf, (const void *)sqjit_math_guard) &&
        sqjit_native_emit_call_rax(&_buf) && GuardResult();
}

bool SQJitX64Calls::ConversionGuard(const SQObjectPtr &key)
{
    return sqjit_native_emit_mov_rdi_mem(&_buf, _closure_slot) &&
        sqjit_native_emit_mov_rsi_i64(&_buf, (SQInteger)(intptr_t)&key) &&
        sqjit_native_emit_mov_rax_ptr(&_buf, (const void *)sqjit_number_conversion_guard) &&
        sqjit_native_emit_call_rax(&_buf) && GuardResult();
}

bool SQJitX64Calls::HoistGuards(const SQBytecodeAnalysis &analysis, SQInteger first, SQInteger last, SQClosure *caller)
{
    _analysis = &analysis;
    if(_closure_parameter >= 0 && !HoistClosureParameter()) return false;
    bool pure = true, conversion_stable = true, string_length_stable = true;
    SQJitKeyFlow keys;
    bool needs_keys = false;
    for(SQInteger ip = first; ip <= last; ++ip)
        needs_keys |= _proto->_instructions[ip].op == _OP_SET;
    if(needs_keys) keys.Build(_proto, analysis, first, last);
    for(SQInteger ip = first; ip <= last; ++ip) {
        const SQBytecodeFacts &f = analysis.facts[ip];
        unsigned char op = _proto->_instructions[ip].op;
        if(f.writes.test(0)) pure = false;
        if(((f.effects & SQ_BC_OUTER) && op != _OP_RETURN) ||
            op == _OP_NEWOBJ || op == _OP_APPENDARRAY) return true;
        if((f.effects & SQ_BC_MUTATE) && op != _OP_CALL && op != _OP_TAILCALL) {
            pure = false;
            if(op != _OP_SET) return true;
            conversion_stable &= !keys.MayEqual(ip, _proto->_instructions[ip]._arg2, _SC("tofloat"));
            string_length_stable &= !keys.MayEqual(ip, _proto->_instructions[ip]._arg2, _SC("len"));
        }
    }
    // Audited calls and scalar leaf bodies cannot mutate or reenter the VM.
    // Member writes retain displaced owners in the undo log, so their release
    // hooks cannot change a delegate until after the native region exits.
    for(SQInteger ip = first; ip <= last; ++ip) {
        const SQInstruction &i = _proto->_instructions[ip];
        if(i.op != _OP_PREPCALLK || i._arg1 < 0 || i._arg1 >= _proto->_nliterals) continue;
        const SQObjectPtr &key = _proto->_literals[i._arg1];
        if(conversion_stable && !_hoisted_conversion && sq_type(key) == OT_STRING && scstrcmp(_stringval(key), _SC("tofloat")) == 0) {
            if(!ConversionGuard(key)) return false;
            _hoisted_conversion = true;
        }
        if(string_length_stable && !_hoisted_string_length && is_length_key(key)) {
            if(!sqjit_native_emit_mov_rdi_mem(&_buf, _closure_slot) ||
                !sqjit_native_emit_mov_rsi_i64(&_buf, (SQInteger)(intptr_t)&key) ||
                !sqjit_native_emit_mov_rax_ptr(&_buf, (const void *)sqjit_string_length_guard) ||
                !sqjit_native_emit_call_rax(&_buf) || !GuardResult()) return false;
            _hoisted_string_length = true;
        }
        if(!pure || i._arg2 != 0) continue;
        if(_loop && _leaf_scratch_slots && sq_type(_entry[0]) == OT_ARRAY) {
            auto *leaf = array_root_leaf(caller,key);
            if(!SQJitLeafPlan::Eligible(leaf)) continue;
            auto *ref = sqjit_keep_weak_reference(_dependencies,leaf->GetWeakRef(OT_FUNCPROTO));
            if(!sqjit_native_emit_mov_rdi_r13(&_buf) ||
               !sqjit_native_emit_mov_rsi_local_mem(&_buf,_closure_slot) ||
               !sqjit_native_emit_mov_rdx_i64(&_buf,(SQInteger)(intptr_t)&key) ||
               !sqjit_native_emit_mov_rcx_imm64(&_buf,(SQInteger)(intptr_t)ref) ||
               !sqjit_native_emit_mov_rax_ptr(&_buf,(const void *)array_root_guard) ||
               !sqjit_native_emit_call_rax(&_buf) || !GuardResult()) return false;
            _hoisted_leaf.push_back({i._arg1,ref});
            continue;
        }
        if(sq_type(_entry[0]) != OT_TABLE) continue;
        SQObjectPtr value;
        if(!_table(_entry[0])->Get(key, value)) continue;
        if(_leaf_scratch_slots && sq_type(value) == OT_CLOSURE && !_closure(value)->_env &&
            SQJitLeafPlan::Eligible(_closure(value)->_function)) {
            bool found = false;
            for(const HoistedLeaf &guard : _hoisted_leaf) found |= guard.literal == i._arg1;
            if(!found) {
                SQWeakRef *reference = sqjit_keep_weak_reference(_dependencies, _closure(value)->_function->GetWeakRef(OT_FUNCPROTO));
                if(!LeafGuard(0, i._arg1, reference)) return false;
                HoistedLeaf guard = {i._arg1, reference};
                _hoisted_leaf.push_back(guard);
            }
            continue;
        }
        if(sq_type(value) != OT_NATIVECLOSURE) continue;
        const SQNativeMathSpec *spec = sqjit_math_spec(_nativeclosure(value));
        if(!spec) continue;
        bool found = false;
        for(const HoistedMath &guard : _hoisted_math) found |= guard.literal == i._arg1;
        if(found) continue;
        // A hoisted check must not replace a cache owner: releasing an old
        // class cache could run release hooks. An uncached table read is pure.
        if(!MathGuard(0, i._arg1, spec, -1)) return false;
        HoistedMath guard = {i._arg1, spec};
        _hoisted_math.push_back(guard);
    }
    return PlanMath(first, last);
}

// The single double argument uses XMM0 and the two outputs use RDI and
// RSI on glibc x86-64. Other C libraries retain their own unary evaluators.
static const void *sincos_target()
{
#if defined(__GLIBC__) && defined(_GNU_SOURCE) && !SQJIT_ABI_WIN64
    return (const void *)::sincos;
#else
    return nullptr;
#endif
}

// Assign a distinct identity to each definition within a basic block.
// A copied argument keeps its identity even if its source is later reused.
// Restrict pairing to consecutive calls so both can use the two existing
// argument scratch slots. No helper call may overwrite a pending result.
bool SQJitX64Calls::PlanMath(SQInteger first, SQInteger last)
{
    if(_hoisted_math.empty() || (_mm_getcsr() & 0xffc0u) != 0x1f80u) return true;
    struct Definition { SQInteger ip, slot; };
    std::vector<Definition> defs(_proto->_stacksize);
    const auto *code = _proto->_instructions;
    auto literal = [&](Definition d) {
        if(d.ip < 0) return false;
        const auto op = code[d.ip].op;
        return op == _OP_LOAD || op == _OP_DLOAD || op == _OP_LOADINT || op == _OP_LOADFLOAT;
    };
    auto plan = [&](SQInteger ip, const SQNativeMathSpec *spec, MathAction action) {
        if(_math.empty()) _math.resize(_proto->_ninstructions);
        _math[ip] = {spec, action};
    };
    SQInteger previous = -1;
    Definition argument = {};
    const SQNativeMathSpec *previous_math = nullptr;
    for(SQInteger ip=first; ip<=last; ++ip) {
        if(ip == first || _analysis->leaders[ip]) {
            for(SQInteger n=0; n<_proto->_stacksize; ++n) defs[n] = {-1, n};
            previous = -1;
        }
        const auto &i = code[ip];
        if(i.op == _OP_MOVE || i.op == _OP_DMOVE) {
            defs[i._arg0] = defs[i._arg1];
            if(i.op == _OP_DMOVE) defs[i._arg2] = defs[i._arg3];
            continue;
        }
        if(i.op == _OP_CALL || i.op == _OP_TAILCALL) {
            const auto callee = defs[i._arg1];
            const auto *prep = callee.ip >= 0 ? &code[callee.ip] : nullptr;
            const SQNativeMathSpec *spec = nullptr;
            if(prep && prep->op == _OP_PREPCALLK && prep->_arg0 == i._arg1 &&
                prep->_arg2 == 0 && prep->_arg3 == i._arg2)
                for(const auto &guard : _hoisted_math)
                    if(guard.literal == prep->_arg1 && guard.spec->nargs + 1 == i._arg3)
                        spec = guard.spec;
            if(spec && literal(defs[i._arg2+1]) &&
                (spec->nargs == 1 || literal(defs[i._arg2+2]))) {
                plan(ip, spec, Fold);
                previous = -1;
            } else if(sincos_target() && spec && (spec->kind == SQ_NATIVE_MATH_SIN || spec->kind == SQ_NATIVE_MATH_COS)) {
                const auto current = defs[i._arg2+1];
                if(previous >= 0 && previous_math->kind != spec->kind &&
                   current.ip == argument.ip && current.slot == argument.slot) {
                    plan(previous, previous_math, Pair);
                    plan(ip, spec, Reuse);
                    previous = -1;
                } else {
                    previous = ip;
                    previous_math = spec;
                    argument = current;
                }
            } else {
                previous = -1;
            }
        }
        for(SQInteger n=0; n<_proto->_stacksize; ++n)
            if(_analysis->facts[ip].writes.test(n)) defs[n] = {ip, n};
    }
    // The C library may use a different implementation in non-default
    // modes. Recheck on every entry before the first native effect.
    return _math.empty() || (sqjit_native_emit_default_fp_check(&_buf, _closure_slot + 2) && _guard());
}

bool SQJitX64Calls::EmitMath(const SQInstruction &i, const SQNativeMathSpec &spec)
{
    const SQInteger ip = &i - _proto->_instructions;
    const MathPlan plan = _math.empty() ? MathPlan{} : _math[ip];
    if(plan.spec && plan.spec != &spec) return false;
    const SQInteger scratch = _closure_slot + 2;
    if(plan.action == Fold) {
        // Evaluate only guarded literal calls. A rejected compilation or
        // an untaken branch must not affect the host's FP flags or errno.
        fenv_t env;
        const int saved_errno = errno;
        if(feholdexcept(&env) != 0) return false;
        auto value = [&](SQInteger slot, SQFloat &out) {
            const auto &s = _slots[slot];
            if(!s.known_const) return false;
            if(s.kind == SQ_JIT_SLOT_FLOAT) out = s.float_const_value;
            else if(s.kind == SQ_JIT_SLOT_INT) out = (SQFloat)s.const_value;
            else return false;
            return true;
        };
        SQFloat x, y, result = 0;
        bool known = value(i._arg2 + 1, x) && (spec.nargs == 1 || value(i._arg2 + 2, y));
        if(known) result = spec.nargs == 1 ? spec.unary(x) : spec.binary(x, y);
        fesetenv(&env);
        errno = saved_errno;
        if(known) return sqjit_native_emit_mov_local_float_const(&_buf, i._arg0, result);
    }
    SQInteger left = FloatArgument(i._arg2 + 1, scratch);
    SQInteger right = spec.nargs == 2 ? FloatArgument(i._arg2 + 2, scratch + 1) : -1;
    if(left < 0 || (spec.nargs == 2 && right < 0)) return false;
    // Each call still checks its prepared callee and the argument type.
    // scratch can be overwritten by integer conversion, scratch+1 cannot.
    if(plan.action == Reuse)
        return sqjit_native_emit_mov_xmm0_local_float(&_buf, scratch + 1) &&
            sqjit_native_emit_mov_local_float_xmm0(&_buf, i._arg0);
    if(!sqjit_native_emit_mov_xmm0_local_float(&_buf, left) ||
       (right >= 0 && !sqjit_native_emit_mov_xmm1_local_float(&_buf, right))) return false;
    // Helper calls spill the volatile XMM cache. Arguments already copied
    // into XMM0/1 and dead on return need no stores to the private frame.
    if(_buf.cache_floats && !sqjit_native_math_is_inline(spec.kind)) {
        for(SQInteger n=0; n<_proto->_stacksize; ++n)
            if((!_loop || _private_slots.test(n)) &&
                (n == i._arg0 || !_analysis->live_in[ip+1].test(n)))
                sqjit_native_discard_float_slot(&_buf, n);
        sqjit_native_discard_float_slot(&_buf, scratch);
        sqjit_native_discard_float_slot(&_buf, scratch + 1);
    }
    if(plan.action == Pair) {
        const SQInteger sine = spec.kind == SQ_NATIVE_MATH_SIN ? scratch : scratch + 1;
        const SQInteger cosine = spec.kind == SQ_NATIVE_MATH_COS ? scratch : scratch + 1;
        return sqjit_native_emit_lea_rdi_mem(&_buf, sine) &&
            sqjit_native_emit_lea_rsi_mem(&_buf, cosine) &&
            sqjit_native_emit_mov_rax_ptr(&_buf, sincos_target()) &&
            sqjit_native_emit_call_rax(&_buf) &&
            sqjit_native_emit_mov_xmm0_local_float(&_buf, scratch) &&
            sqjit_native_emit_mov_local_float_xmm0(&_buf, i._arg0);
    }
    return sqjit_native_emit_scalar_math(_buf, spec) &&
        sqjit_native_emit_mov_local_float_xmm0(&_buf, i._arg0);
}

void SQJitX64Calls::Begin(const SQInstruction &inst)
{
    if(inst.op == _OP_CALL || inst.op == _OP_TAILCALL) return;
    SQBytecodeFacts facts = sq_bytecode_facts(inst, 0, _proto->_stacksize);
    for(SQInteger n = 0; n < _proto->_stacksize; ++n)
        if(facts.writes.test(n) || (_prepared[n].receiver >= 0 && facts.writes.test(_prepared[n].receiver)) ||
            facts.target >= 0 || !facts.fallthrough) _prepared[n] = Prepared();
}

bool SQJitX64Calls::GuardResult()
{
    return sqjit_native_emit_cmp_rax_i32(&_buf, SQ_JIT_NATIVE_RETURNED) && _guard();
}

bool SQJitX64Calls::CopyScalar(SQInteger target, SQInteger source)
{
    if(target < 0 || target >= _proto->_stacksize || source < 0 || source >= _proto->_stacksize) return false;
    SQJitSlotKind kind = _slots[source].kind;
    if(kind == SQ_JIT_SLOT_STACK_OBJECT && _slots[source].stack_object_reg >= 0) {
        SQObjectType observed = sq_type(_entry[_slots[source].stack_object_reg]);
        if(observed == OT_FLOAT) { if(!_ensure_float(source)) return false; }
        else if(observed == OT_INTEGER) { if(!_ensure_int(source)) return false; }
        else if(observed == OT_BOOL) {
            SQInteger reg = _slots[source].stack_object_reg;
            if(!sqjit_native_emit_cmp_stack_type_i32(&_buf, reg, OT_BOOL) || !_guard() ||
                !sqjit_native_emit_mov_rax_stack_value(&_buf, reg) ||
                !sqjit_native_emit_mov_mem_rax(&_buf, source)) return false;
            _slots[source].MarkScalar(SQ_JIT_SLOT_BOOL, false);
            _slots[source].entry_loaded = _loop;
        }
        else return false;
        kind = _slots[source].kind;
    }
    if(kind == SQ_JIT_SLOT_FLOAT) {
        if(!_ensure_float(source) || !sqjit_native_emit_copy_float(&_buf, target, source)) return false;
    }
    else if(kind == SQ_JIT_SLOT_INT || kind == SQ_JIT_SLOT_BOOL) {
        if((kind == SQ_JIT_SLOT_INT && !_ensure_int(source)) ||
            !sqjit_native_emit_mov_rax_mem(&_buf, source) || !sqjit_native_emit_mov_mem_rax(&_buf, target)) return false;
    }
    else return false;
    bool entry_loaded = _slots[target].entry_loaded || _slots[source].entry_loaded;
    _slots[target] = _slots[source];
    _slots[target].dirty = _loop;
    _slots[target].entry_loaded = entry_loaded;
    return true;
}

// PREPCALL swaps the prepared callee into its target. When that same
// target held the literal key, the key becomes the VM temporary.
static SQInteger publish_prepared_key(SQJitContext *ctx, const SQObjectPtr *key)
{
    if(!ctx->active_vm) return SQ_JIT_NATIVE_RETURNED;
    SQJitWriteLog *log = ctx->active_logs;
    return log && !log->HasParent() && log->PublishStackWrite(&ctx->active_vm->temp_reg, *key, false)
        ? SQ_JIT_NATIVE_RETURNED : SQ_JIT_NATIVE_GUARD_FAILED;
}

SQSlotSet sqjit_x64_captured_locals(SQFunctionProto *proto)
{
    SQSlotSet captured;
    for(SQInteger n = 0; n < proto->_nfunctions; ++n) {
        if(sq_type(proto->_functions[n]) != OT_FUNCPROTO) return captured.set();
        SQFunctionProto *child = _funcproto(proto->_functions[n]);
        for(SQInteger k = 0; k < child->_noutervalues; ++k) {
            const SQOuterVar &outer = child->_outervalues[k];
            if(outer._type != otLOCAL) continue;
            if(sq_type(outer._src) != OT_INTEGER || _integer(outer._src) < 0 ||
                _integer(outer._src) >= proto->_stacksize) return captured.set();
            captured.set(_integer(outer._src));
        }
    }
    return captured;
}

// Both call temporaries stay private until CALL consumes them. A side exit
// before CALL rolls back the entire native entry and replays PREPCALL.
static SQInteger register_math_literal(SQFunctionProto *proto, const SQBytecodeAnalysis &analysis,
    SQInteger ip, SQInteger first, SQInteger last)
{
    const SQInstruction &prep = proto->_instructions[ip];
    const SQInteger callee = prep._arg0, receiver = prep._arg3;
    if(ip <= first || analysis.leaders[ip] || callee != prep._arg1 || callee < proto->_nparameters ||
        receiver != callee + 1 || receiver >= proto->_stacksize) return -1;
    const SQInstruction &load = proto->_instructions[ip - 1];
    SQInteger literal;
    if(load.op == _OP_LOAD && load._arg0 == callee) literal = load._arg1;
    else if(load.op == _OP_DLOAD && load._arg2 == callee) literal = load._arg3;
    else return -1;
    const SQSlotSet captured = sqjit_x64_captured_locals(proto);
    if(captured.test(callee) || captured.test(receiver)) return -1;
    for(++ip; ip <= last && !analysis.leaders[ip]; ++ip) {
        const SQInstruction &i = proto->_instructions[ip];
        if(i.op == _OP_CALL && i._arg1 == callee && i._arg2 == receiver && i._arg0 == callee &&
            !analysis.live_in[ip + 1].test(receiver)) return literal;
        const SQBytecodeFacts &f = analysis.facts[ip];
        if(!sqjit_native_scalar_opcode((SQOpcode)i.op) || f.reads.test(callee) || f.writes.test(callee) ||
            f.reads.test(receiver) || f.writes.test(receiver)) break;
    }
    return -1;
}

bool SQJitX64Calls::Prepare(const SQInstruction &i, SQInteger first, SQInteger last)
{
    const SQInteger ip = &i - _proto->_instructions;
    const bool register_key = i.op == _OP_PREPCALL;
    const SQInteger literal = register_key ? register_math_literal(_proto, *_analysis, ip, first, last) : i._arg1;
    if(literal < 0 || literal >= _proto->_nliterals || i._arg0 >= _proto->_stacksize ||
        i._arg2 >= _proto->_stacksize || i._arg3 >= _proto->_stacksize) return false;
    const SQObjectPtr &key = _proto->_literals[literal];
    SQJitSlotState source = _slots[i._arg2];
    if(register_key && (sq_type(key) != OT_STRING || source.kind != SQ_JIT_SLOT_STACK_OBJECT ||
        source.stack_object_reg < 0 || sq_type(_entry[source.stack_object_reg]) != OT_TABLE)) return false;
    Prepared prepared;
    prepared.receiver = i._arg3;
    const bool stack_string = source.kind == SQ_JIT_SLOT_STACK_OBJECT &&
        source.stack_object_reg >= 0 && sq_type(_entry[source.stack_object_reg]) == OT_STRING;
    if((source.kind == SQ_JIT_SLOT_STRING_PTR || stack_string) && is_length_key(key)) {
        // Only borrow a stack argument across the immediately following
        // zero-argument call. Heap reads already carry their ownership guard.
        if(stack_string || !_loop) {
            if(ip >= last || _analysis->leaders[ip + 1]) return false;
            const SQInstruction &call = _proto->_instructions[ip + 1];
            if((call.op != _OP_CALL && call.op != _OP_TAILCALL) ||
                call._arg1 != i._arg0 || call._arg2 != i._arg3 || call._arg3 != 1 ||
                _analysis->live_in[ip + 2].test(i._arg3)) return false;
        }
        if(!_hoisted_string_length && (!sqjit_native_emit_mov_rdi_mem(&_buf, _closure_slot) ||
            !sqjit_native_emit_mov_rsi_i64(&_buf, (SQInteger)(intptr_t)&key) ||
            !sqjit_native_emit_mov_rax_ptr(&_buf, (const void *)sqjit_string_length_guard) ||
            !sqjit_native_emit_call_rax(&_buf) || !GuardResult())) return false;
        if(stack_string) {
            if(!sqjit_native_emit_cmp_stack_type_i32(&_buf, source.stack_object_reg, OT_STRING) ||
               !_guard() || !sqjit_native_emit_mov_rax_stack_value(&_buf, source.stack_object_reg)) return false;
        }
        else if(!sqjit_native_emit_mov_rax_mem(&_buf, i._arg2)) return false;
        if(!sqjit_native_emit_mov_mem_rax(&_buf, i._arg3)) return false;
        _slots[i._arg3] = source;
        prepared.string_length = true;
    }
    else if((source.kind == SQ_JIT_SLOT_INT || source.kind == SQ_JIT_SLOT_FLOAT) &&
        sq_type(key) == OT_STRING && scstrcmp(_stringval(key), _SC("tofloat")) == 0) {
        if(!_hoisted_conversion && !ConversionGuard(key)) return false;
        if(source.kind == SQ_JIT_SLOT_FLOAT) {
            if(!_ensure_float(i._arg2) || !sqjit_native_emit_mov_xmm0_local_float(&_buf, i._arg2) ||
                !sqjit_native_emit_mov_local_float_xmm0(&_buf, i._arg3)) return false;
        }
        else if(!_ensure_int(i._arg2) || !sqjit_native_emit_mov_rax_mem(&_buf, i._arg2) ||
            !sqjit_native_emit_mov_mem_rax(&_buf, i._arg3)) return false;
        _slots[i._arg3].MarkScalar(source.kind, _loop);
        _slots[i._arg3].entry_loaded = _loop;
        prepared.conversion = true;
    }
    else if(_loop && !register_key && i._arg2 == 0 && source.kind == SQ_JIT_SLOT_STACK_OBJECT &&
            source.stack_object_reg == 0 && sq_type(_entry[0]) == OT_ARRAY) {
        for(const auto &guard : _hoisted_leaf)
            if(guard.literal == literal && sq_type(guard.prototype->_obj) == OT_FUNCPROTO)
                prepared.leaf = _funcproto(guard.prototype->_obj);
        if(!prepared.leaf) return false;
        _slots[i._arg3] = source;
    }
    else if(source.kind == SQ_JIT_SLOT_STACK_OBJECT && source.stack_object_reg >= 0 &&
        sq_type(_entry[source.stack_object_reg]) == OT_TABLE) {
        SQObjectPtr value;
        if(!_table(_entry[source.stack_object_reg])->Get(key, value)) return false;
        bool hoisted = false;
        if(!register_key && _leaf_scratch_slots && sq_type(value) == OT_CLOSURE && !_closure(value)->_env &&
            SQJitLeafPlan::Eligible(_closure(value)->_function)) {
            prepared.leaf = _closure(value)->_function;
            SQWeakRef *reference = sqjit_keep_weak_reference(_dependencies, prepared.leaf->GetWeakRef(OT_FUNCPROTO));
            if(i._arg2 == 0 && source.stack_object_reg == 0)
                for(const HoistedLeaf &guard : _hoisted_leaf)
                    hoisted |= guard.literal == literal && guard.prototype == reference;
            if(!hoisted && !LeafGuard(source.stack_object_reg, literal, reference)) return false;
        }
        else {
            if(sq_type(value) != OT_NATIVECLOSURE || !(prepared.math = sqjit_math_spec(_nativeclosure(value)))) return false;
            if(i._arg2 == 0 && source.stack_object_reg == 0)
                for(const HoistedMath &guard : _hoisted_math)
                    hoisted |= guard.literal == literal && guard.spec == prepared.math;
            if(!hoisted && !MathGuard(source.stack_object_reg, literal, prepared.math, ip)) return false;
        }
        _slots[i._arg3] = source;
    }
    else return false;
    if(register_key && (!sqjit_native_emit_mov_rdi_i64(&_buf, (SQInteger)(intptr_t)&sqjit_context(_proto->_sharedstate)) ||
        !sqjit_native_emit_mov_rsi_i64(&_buf, (SQInteger)(intptr_t)&key) ||
        !sqjit_native_emit_mov_rax_ptr(&_buf, (const void *)publish_prepared_key) ||
        !sqjit_native_emit_call_rax(&_buf) || !GuardResult())) return false;
    _slots[i._arg0].Reset();
    _prepared[i._arg0] = prepared;
    return true;
}

bool SQJitX64Calls::ConvertInteger(SQInteger from, SQInteger to)
{
    return _ensure_int(from) && sqjit_native_emit_mov_rax_mem(&_buf, from) &&
        sqjit_native_emit_convert_rax_float(&_buf) && sqjit_native_emit_mov_local_float_xmm0(&_buf, to);
}

SQInteger SQJitX64Calls::FloatArgument(SQInteger slot, SQInteger scratch)
{
    if(_slots[slot].kind == SQ_JIT_SLOT_FLOAT ||
        (_slots[slot].kind == SQ_JIT_SLOT_STACK_OBJECT && _slots[slot].stack_object_reg >= 0 &&
         sq_type(_entry[_slots[slot].stack_object_reg]) == OT_FLOAT)) return _ensure_float(slot) ? slot : -1;
    return ConvertInteger(slot, scratch) ? scratch : -1;
}

bool SQJitX64Calls::Call(const SQInstruction &i, bool scalar_temp, SQInteger temp_type)
{
    if(i._arg0 == 0xFF || i._arg1 < 0 || i._arg1 >= _proto->_stacksize ||
        i._arg2 + i._arg3 > _proto->_stacksize) return false;
    Prepared prepared = _prepared[i._arg1];
    _prepared[i._arg1] = Prepared();
    _prepared[i._arg0] = Prepared();
    if(i._arg1 == _closure_parameter)
        return InlineLeaf(_closure(_entry[_closure_parameter])->_function, i, scalar_temp, temp_type, _capture_kinds);
    if(prepared.receiver != i._arg2) return false;
    if(prepared.string_length && i._arg3 == 1) {
        // The receiver is retained by the heap, a literal or the loop undo log.
        // Identity was checked at PREPCALLK, before evaluating any arguments.
        if(!sqjit_native_emit_mov_rax_mem(&_buf, i._arg2) ||
            !sqjit_native_emit_u8(&_buf, 0x48) || !sqjit_native_emit_u8(&_buf, 0x8b) ||
            !sqjit_native_emit_u8(&_buf, 0x80) || !sqjit_native_emit_i32(&_buf, offsetof(SQString, _len)) ||
            !sqjit_native_emit_mov_mem_rax(&_buf, i._arg0)) return false;
        _slots[i._arg0].MarkScalar(SQ_JIT_SLOT_INT, _loop);
        _slots[i._arg0].entry_loaded = _loop;
        return true;
    }
    if(prepared.leaf) return InlineLeaf(prepared.leaf, i, scalar_temp, temp_type);
    if(prepared.conversion && i._arg3 == 1) {
        if(_slots[i._arg2].kind == SQ_JIT_SLOT_FLOAT) {
            if(!_ensure_float(i._arg2) || !sqjit_native_emit_mov_xmm0_local_float(&_buf, i._arg2) ||
                !sqjit_native_emit_mov_local_float_xmm0(&_buf, i._arg0)) return false;
        }
        else if(!ConvertInteger(i._arg2, i._arg0)) return false;
    }
    else if(prepared.math && i._arg3 == prepared.math->nargs + 1) {
        if(!EmitMath(i, *prepared.math)) return false;
    }
    else return false;
    _slots[i._arg0].MarkScalar(SQ_JIT_SLOT_FLOAT, _loop);
    _slots[i._arg0].entry_loaded = _loop;
    return true;
}

static SQInteger leaf_temp_is_scalar(SQJitContext *ctx)
{
    return !ctx->active_vm || !ISREFCOUNTED(sq_type(ctx->active_vm->temp_reg));
}

bool SQJitX64Calls::InlineLeaf(SQFunctionProto *callee, const SQInstruction &call, bool scalar_temp, SQInteger temp_type,
    const std::vector<SQJitSlotKind> &captures)
{
    if(call._arg3 != callee->_nparameters || _inlined_instructions + callee->_ninstructions > 256 ||
        _leaf_scratch_slots < SQJitLeafPlan::MAX_SLOTS + 2 + (SQInteger)captures.size()) return false;
    std::vector<SQJitSlotKind> arguments(call._arg3, SQ_JIT_SLOT_UNKNOWN);
    for(SQInteger n = 1; n < call._arg3; ++n) {
        SQInteger slot = call._arg2 + n;
        if(!CopyScalar(slot, slot)) return false;
        arguments[n] = _slots[slot].kind;
    }
    SQJitLeafPlan plan;
    if(!plan.Build(callee, arguments, false, captures)) return false;
    // Inlined leaves have no journal of their own. A conditional jump may
    // release an owner in the VM temporary. Replay before entering the leaf
    // unless the caller already established that the temporary is scalar.
    if(!scalar_temp) for(SQInteger ip = 0; ip < callee->_ninstructions; ++ip) {
        if(callee->_instructions[ip].op != _OP_JCMP || !plan.instructions[ip].reachable) continue;
        // The comparison journal already holds the address of the current
        // temporary's tag. Test it in place, even when the previous
        // bytecode may have replaced the temporary since loop entry.
        if(temp_type >= 0) {
            if(!sqjit_native_emit_mov_rcx_mem(&_buf, temp_type) ||
               !sqjit_native_emit_u8(&_buf, 0xf7) || !sqjit_native_emit_u8(&_buf, 0x01) ||
               !sqjit_native_emit_i32(&_buf, SQOBJECT_REF_COUNTED) || !_guard()) return false;
            break;
        }
        if(!sqjit_native_emit_mov_rdi_i64(&_buf, (SQInteger)(intptr_t)&sqjit_context(_proto->_sharedstate)) ||
            !sqjit_native_emit_mov_rax_ptr(&_buf, (const void *)leaf_temp_is_scalar) ||
            !sqjit_native_emit_call_rax(&_buf) || !sqjit_native_emit_cmp_rax_i32(&_buf, 1) || !_guard()) return false;
        break;
    }
    const SQInteger scratch = _closure_slot + 4;
    // Private copies preserve pass-by-value parameters and prevent a callee's
    // temporaries from overwriting caller arguments or an outer prepared call.
    for(SQInteger n = 1; n < call._arg3; ++n) {
        SQInteger from = call._arg2 + n, to = scratch + n;
        if(arguments[n] == SQ_JIT_SLOT_FLOAT) {
            if(!sqjit_native_emit_copy_float(&_buf, to, from)) return false;
        }
        else if(!sqjit_native_emit_mov_rax_mem(&_buf, from) || !sqjit_native_emit_mov_mem_rax(&_buf, to)) return false;
    }
    // The private argument copies are complete. Caller names dead after this
    // call need no preservation while lowering the callee. Loop VM locals
    // retain their existing conservative exit-writeback contract.
    if(!_loop && _analysis) {
        SQInteger next = &call - _proto->_instructions + 1;
        for(SQInteger n=0; n<_proto->_stacksize; ++n)
            if(!_analysis->live_in[next].test(n)) sqjit_native_discard_float_slot(&_buf, n);
    }
    if(!sqjit_x64_inline_leaf(_buf, callee, plan, scratch, call._arg0, _guard,
        _closure_slot + 3 + _leaf_scratch_slots)) return false;
    _slots[call._arg0].MarkScalar(plan.return_kind, _loop);
    _slots[call._arg0].entry_loaded = _loop;
    _inlined_instructions += callee->_ninstructions;
    return true;
}
