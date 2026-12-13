#include "sqpcheader.h"
#include "sqvm.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqtable.h"
#include "sqmembercache.h"
#include "sqjit_backend.h"
#include "sqjit_intrinsics.h"
#include "sqjit_dispatch.h"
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
SQInteger sqjit_number_conversion_guard(SQClosure *closure, const SQObjectPtr *key)
{
    return sqjit_number_delegate_guard(closure, key, sq_native_number_tofloat());
}

static bool matches_number_delegate(SQNativeClosure *callee, SQFUNCTION expected)
{
    // A bound native closure replaces the numeric receiver before executing.
    return !callee->_env && !callee->_leaf && !callee->_noutervalues &&
        callee->_function == expected && callee->_nparamscheck == 1 &&
        callee->_typecheck.size() == 1 && callee->_typecheck[0] == (_RT_INTEGER | _RT_FLOAT | _RT_BOOL);
}

SQInteger sqjit_number_delegate_guard(SQClosure *closure, const SQObjectPtr *key, SQFUNCTION expected)
{
    if(!closure || !key) return SQ_JIT_NATIVE_GUARD_FAILED;
    SQObjectPtr value;
    if(!_table(_opt_ss(closure)->_number_default_delegate)->Get(*key, value) || sq_type(value) != OT_NATIVECLOSURE)
        return SQ_JIT_NATIVE_GUARD_FAILED;
    SQNativeClosure *callee = _nativeclosure(value);
    return matches_number_delegate(callee, expected) ?
        SQ_JIT_NATIVE_RETURNED : SQ_JIT_NATIVE_GUARD_FAILED;
}

#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
// Fuse a prepared numeric conversion with its immediately following CALL.
// PREPCALLK has already resolved the live delegate and populated both slots.
void sqjit_try_number_call(SQVM *vm, const SQInstruction &prep)
{
    auto *frame = vm->ci;
    const auto *proto = _closure(frame->_closure)->_function;
    const auto *call = frame->_ip;
    if(call >= proto->_instructions + proto->_ninstructions ||
       call->op != _OP_CALL || call->_arg1 != prep._arg0 || call->_arg2 != prep._arg3 ||
       call->_arg3 != 1 || vm->_debughook || vm->_nnativecalls >= MAX_NATIVE_CALLS) return;

    const SQInteger base = vm->_stackbase + call->_arg2;
    SQObjectPtr *stack = vm->_stack._vals;
    const auto &target = stack[vm->_stackbase + prep._arg0];
    if(base + 1 + MIN_STACK_OVERHEAD > (SQInteger)vm->_stack.size() ||
       (vm->_openouters && vm->_openouters->_valptr >= stack + base) ||
       !sq_isnumeric(stack[base]) || sq_type(target) != OT_NATIVECLOSURE ||
       !matches_number_delegate(_nativeclosure(target), sq_native_number_tofloat())) return;

    // A normal native call pushes its scalar result just above the receiver.
    // Leave stale references to CallNative so release hooks see its frame.
    if(base >= vm->_top || ISREFCOUNTED(sq_type(stack[base + 1])) ||
       (base + 2 >= vm->_top && sq_type(stack[base + 2]) != OT_NULL)) return;
    const SQFloat value = tofloat(stack[base]);
    ++frame->_ip;
    if(base + 1 < vm->_top) stack[base + 1] = value;
    else stack[base + 1].Null();
    if(call->_arg0 != 0xFF) stack[vm->_stackbase + call->_arg0] = value;
}
#endif
