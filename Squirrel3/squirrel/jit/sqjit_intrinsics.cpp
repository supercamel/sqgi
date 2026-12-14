#include "sqpcheader.h"
#include "sqvm.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqtable.h"
#include "sqmembercache.h"
#include "sqjit_backend.h"
#include "sqjit_intrinsics.h"
#include "sqjit_numeric.h"

bool sqjit_numbers_match(const std::vector<SQJitNumericBinding> &numbers, SQObjectPtr *stack, SQClosure *closure)
{
    for(const auto &binding : numbers) {
        if(binding.kind > 0) {
            SQObjectPtr target;
            if(!_table(stack[0])->GetRaw(binding.key, target) || sq_type(target) != OT_NATIVECLOSURE ||
                _nativeclosure(target)->_env) return false;
            const auto *spec = sqjit_math_spec(_nativeclosure(target));
            if(!spec || spec->kind != binding.kind) return false;
        } else if(sqjit_number_delegate_guard(closure, &binding.key, binding.kind == SQ_JIT_TO_INTEGER ?
                sq_native_number_tointeger() : sq_native_number_tofloat()) != SQ_JIT_NATIVE_RETURNED)
            return false;
    }
    return true;
}

const SQNativeMathSpec *sqjit_math_spec(SQNativeClosure *closure)
{
    if(!closure) return NULL;
    const SQNativeMathSpec *spec = sq_native_math_spec(closure->_function);
    if(!spec || closure->_nparamscheck != spec->nargs + 1 ||
        closure->_typecheck.size() != (SQUnsignedInteger)(spec->nargs + 1) || closure->_typecheck[0] != -1) return NULL;
    for(SQInteger n = 1; n <= spec->nargs; ++n)
        if(closure->_typecheck[n] != (_RT_INTEGER | _RT_FLOAT)) return NULL;
    return spec;
}

SQInteger sqjit_math_unary(SQInteger op, const SQFloat *arg, SQFloat *out)
{
    const SQNativeMathSpec *spec = sq_native_math_spec((SQNativeMathKind)op);
    if(!spec || !spec->unary || !arg || !out) return SQ_JIT_NATIVE_GUARD_FAILED;
    *out = spec->unary(*arg);
    return SQ_JIT_NATIVE_RETURNED;
}
SQInteger sqjit_math_binary(SQInteger op, const SQFloat *left, const SQFloat *right, SQFloat *out)
{
    const SQNativeMathSpec *spec = sq_native_math_spec((SQNativeMathKind)op);
    if(!spec || !spec->binary || !left || !right || !out) return SQ_JIT_NATIVE_GUARD_FAILED;
    *out = spec->binary(*left, *right);
    return SQ_JIT_NATIVE_RETURNED;
}
SQInteger sqjit_integer_to_float(SQInteger value, SQFloat *out)
{
    if(!out) return SQ_JIT_NATIVE_GUARD_FAILED;
    *out = (SQFloat)value;
    return SQ_JIT_NATIVE_RETURNED;
}
SQInteger sqjit_math_guard(SQObjectPtr *stack, SQInteger base, const SQObjectPtr *key, SQInteger kind, SQMemberCache *cache)
{
    if(!stack || !key || base < 0 || base >= MAX_FUNC_STACKSIZE || sq_type(stack[base]) != OT_TABLE)
        return SQ_JIT_NATIVE_GUARD_FAILED;
    SQObjectPtr value;
    if(!(sq_member_cache_hit(cache, stack[base], *key, value) || sq_member_cache_fill(cache, stack[base], *key, value)) || sq_type(value) != OT_NATIVECLOSURE)
        return SQ_JIT_NATIVE_GUARD_FAILED;
    const SQNativeMathSpec *spec = sqjit_math_spec(_nativeclosure(value));
    return spec && spec->kind == kind ? SQ_JIT_NATIVE_RETURNED : SQ_JIT_NATIVE_GUARD_FAILED;
}
SQInteger sqjit_string_length_guard(SQClosure *closure, const SQObjectPtr *key)
{
    SQObjectPtr value;
    if(!closure || !_table(_opt_ss(closure)->_string_default_delegate)->Get(*key, value) ||
        sq_type(value) != OT_NATIVECLOSURE) return 0;
    SQNativeClosure *c = _nativeclosure(value);
    return !c->_env && !c->_leaf && !c->_noutervalues && c->IsLengthFor(OT_STRING) && c->_nparamscheck == 1 &&
        c->_typecheck.size() == 1 && c->_typecheck[0] == _RT_STRING;
}

SQInteger sqjit_number_conversion_guard(SQClosure *closure, const SQObjectPtr *key)
{
    return sqjit_number_delegate_guard(closure, key, sq_native_number_tofloat());
}

SQInteger sqjit_number_delegate_guard(SQClosure *closure, const SQObjectPtr *key, SQFUNCTION expected)
{
    if(!closure || !key) return SQ_JIT_NATIVE_GUARD_FAILED;
    SQObjectPtr value;
    if(!_table(_opt_ss(closure)->_number_default_delegate)->Get(*key, value) || sq_type(value) != OT_NATIVECLOSURE)
        return SQ_JIT_NATIVE_GUARD_FAILED;
    SQNativeClosure *callee = _nativeclosure(value);
    return sq_native_number_matches(callee, expected) ?
        SQ_JIT_NATIVE_RETURNED : SQ_JIT_NATIVE_GUARD_FAILED;
}
