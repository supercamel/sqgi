/*  see copyright notice in squirrel.h */
#include "sqpcheader.h"
#include "sqfuncproto.h"
#include "sqstring.h"
#include "sqvm.h"
#include "sqarray.h"
#include "sqtable.h"
#include "sqclass.h"
#include "sqmemberslot.h"
#include "sqclosure.h"
#include "sqjit.h"
#include "sqjit_backend.h"
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <vector>
#include "sqjit_platform.h"
#include "sqjit_specialize.h"
#include "sqbytecode.h"
#include "sqjit_context.h"
#include "sqjit_call_window.h"
#include "sqjit_write_log.h"
#include "sqjit_intrinsics.h"


static bool sqjit_member_get_value(const SQObjectPtr &target, const SQObjectPtr *key,
    SQObjectPtr &value)
{
    if(!key) {
        return false;
    }
    if(sq_type(target) == OT_TABLE) {
        return _table(target)->Get(*key, value);
    }
    if(sq_type(target) == OT_INSTANCE) {
        return _instance(target)->Get(*key, value);
    }
    return false;
}

static bool sqjit_member_can_set_value(const SQObjectPtr &target, const SQObjectPtr *key)
{
    if(!key) {
        return false;
    }
    if(sq_type(target) == OT_TABLE) {
        SQObjectPtr existing;
        return _table(target)->Get(*key, existing);
    }
    if(sq_type(target) == OT_INSTANCE) {
        SQObjectPtr member;
        return _instance(target)->_class->_members->Get(*key, member) && _isfield(member);
    }
    return false;
}

static bool sqjit_member_set_value(const SQObjectPtr &target, const SQObjectPtr *key,
    const SQObjectPtr &value)
{
    if(!key) {
        return false;
    }
    if(sq_type(target) == OT_TABLE) {
        return _table(target)->Set(*key, value);
    }
    if(sq_type(target) == OT_INSTANCE) {
        return _instance(target)->Set(*key, value);
    }
    return false;
}

static SQInteger sqjit_accessor_entry(SQObjectPtr *stack, SQObjectPtr *outres,
    SQClosure *closure)
{
    if(!stack || !outres || !closure || !closure->_function || !closure->_function->_jit ||
        !closure->_function->_jit->_entry) {
        return SQ_JIT_NATIVE_GUARD_FAILED;
    }

    SQJitNative *native = closure->_function->_jit->_entry;
    SQFunctionProto *proto = closure->_function;
    const bool checked_scratch = native->_native_kind == SQ_JIT_NATIVE_FIELD_ARRAY_CHECKED_ACCESSOR ||
        native->_native_kind == SQ_JIT_NATIVE_FIELD_ARRAY_CHECKED_SETTER ||
        native->_native_kind == SQ_JIT_NATIVE_FIELD_ARRAY_CHECKED_FLOAT_SETTER ||
        native->_native_kind == SQ_JIT_NATIVE_FIELD_ARRAY_CONST_ACCESSOR;
    if(checked_scratch) {
        SQJitContext &ctx = sqjit_context(proto->_sharedstate);
        if(ctx.active_logs) return SQ_JIT_NATIVE_GUARD_FAILED;
        if(ctx.active_vm && !SQJitWriteLog::CanReleaseInContext(ctx,ctx.active_vm->temp_reg))
            return SQ_JIT_NATIVE_GUARD_FAILED;
    }
    if((SQJitNativeKind)native->_native_kind == SQ_JIT_NATIVE_SETTER) {
        SQJitContext &ctx = sqjit_context(proto->_sharedstate);
        if(ctx.active_logs) {
            return SQ_JIT_NATIVE_GUARD_FAILED;
        }
        if(native->_setter_count <= 0 ||
            native->_setter_count > SQ_JIT_NATIVE_MAX_SETTERS ||
            native->_return_slot >= MAX_FUNC_STACKSIZE) {
            return SQ_JIT_NATIVE_GUARD_FAILED;
        }
        SQObjectPtr resolved_arrays[SQ_JIT_NATIVE_MAX_SETTERS];
        SQInteger resolved_indices[SQ_JIT_NATIVE_MAX_SETTERS];
        SQObjectPtr *target_slots[SQ_JIT_NATIVE_MAX_SETTERS];
        bool is_array_set[SQ_JIT_NATIVE_MAX_SETTERS];
        for(SQInteger n = 0; n < native->_setter_count; n++) {
            SQInteger base_slot = native->_setter_base_slots[n];
            SQInteger field_literal_index = native->_setter_field_literal_indices[n];
            SQInteger value_slot = native->_setter_value_slots[n];
            if(base_slot < 0 || base_slot >= MAX_FUNC_STACKSIZE ||
                field_literal_index < 0 || field_literal_index >= proto->_nliterals ||
                value_slot < 0 || value_slot >= MAX_FUNC_STACKSIZE) {
                return SQ_JIT_NATIVE_GUARD_FAILED;
            }
            const SQObjectPtr *field_key = &proto->_literals[field_literal_index];
            is_array_set[n] = native->_setter_array_indices[n] >= 0 || native->_setter_index_slots[n] >= 0;
            if(is_array_set[n]) {
                SQObjectPtr array_value;
                if(!sqjit_member_get_value(stack[base_slot], field_key, array_value) ||
                    sq_type(array_value) != OT_ARRAY) {
                    return SQ_JIT_NATIVE_GUARD_FAILED;
                }
                SQInteger index = native->_setter_array_indices[n];
                SQInteger index_slot = native->_setter_index_slots[n];
                if(index_slot >= 0) {
                    if(index_slot >= MAX_FUNC_STACKSIZE ||
                        sq_type(stack[index_slot]) != OT_INTEGER) {
                        return SQ_JIT_NATIVE_GUARD_FAILED;
                    }
                    index = _integer(stack[index_slot]);
                }
                if(index < 0 || (SQUnsignedInteger)index >= (SQUnsignedInteger)_array(array_value)->Size()) {
                    return SQ_JIT_NATIVE_GUARD_FAILED;
                }
                resolved_arrays[n] = array_value;
                resolved_indices[n] = index;
                target_slots[n] = &_array(array_value)->_values[index];
            }
            else {
                SQObjectPtr *slot = NULL;
                if(sq_type(stack[base_slot]) == OT_TABLE) {
                    slot = _table(stack[base_slot])->GetRawSlot(*field_key);
                }
                else if(sq_type(stack[base_slot]) == OT_INSTANCE) {
                    slot = sq_member_raw_slot(stack[base_slot], *field_key);
                }
                if(!slot) {
                    return SQ_JIT_NATIVE_GUARD_FAILED;
                }
                target_slots[n] = slot;
            }
        }
        for(SQInteger n = 0; n < native->_setter_count; n++) {
            for(SQInteger m = 0; m < n; m++) {
                if(target_slots[m] == target_slots[n]) {
                    return SQ_JIT_NATIVE_GUARD_FAILED;
                }
            }
            const SQObjectPtr &old_val = *target_slots[n];
            if(ISREFCOUNTED(sq_type(old_val))) {
                SQInteger alias_drops = 1;
                for(SQInteger m = 0; m < native->_setter_count; m++) {
                    if(m != n && ISREFCOUNTED(sq_type(*target_slots[m])) &&
                       _refcounted(*target_slots[m]) == _refcounted(old_val)) {
                        alias_drops++;
                    }
                }
                if(!SQJitWriteLog::CanReleaseInContext(ctx, old_val, alias_drops)) {
                    return SQ_JIT_NATIVE_GUARD_FAILED;
                }
            }
        }
        for(SQInteger n = 0; n < native->_setter_count; n++) {
            SQInteger value_slot = native->_setter_value_slots[n];
            if(is_array_set[n]) {
                _array(resolved_arrays[n])->Set(resolved_indices[n], stack[value_slot]);
            }
            else {
                const SQObjectPtr *field_key = &proto->_literals[native->_setter_field_literal_indices[n]];
                sqjit_member_set_value(stack[native->_setter_base_slots[n]], field_key, stack[value_slot]);
            }
        }
        if(native->_return_slot >= 0) {
            *outres = stack[native->_return_slot];
        }
        else {
            outres->Null();
        }
        return SQ_JIT_NATIVE_RETURNED;
    }

    if(native->_base_slot < 0 || native->_base_slot >= MAX_FUNC_STACKSIZE ||
        native->_field_literal_index < 0 ||
        native->_field_literal_index >= proto->_nliterals) {
        return SQ_JIT_NATIVE_GUARD_FAILED;
    }

    SQObjectPtr value;
    if(!sqjit_member_get_value(stack[native->_base_slot],
        &proto->_literals[native->_field_literal_index], value)) {
        return SQ_JIT_NATIVE_GUARD_FAILED;
    }

    switch((SQJitNativeKind)native->_native_kind) {
        case SQ_JIT_NATIVE_FIELD_ACCESSOR:
            *outres = value;
            return SQ_JIT_NATIVE_RETURNED;
        case SQ_JIT_NATIVE_FIELD_ARRAY_CONST_ACCESSOR:
            if(sq_type(value) != OT_ARRAY || native->_array_index < 0 ||
                !_array(value)->Get(native->_array_index, *outres)) {
                return SQ_JIT_NATIVE_GUARD_FAILED;
            }
            {
                SQJitContext &ctx = sqjit_context(proto->_sharedstate);
                if(ctx.active_vm) ctx.active_vm->temp_reg.Null();
            }
            return SQ_JIT_NATIVE_RETURNED;
        case SQ_JIT_NATIVE_FIELD_ARRAY_CHECKED_ACCESSOR:
            // The proof below folds only the VM's builtin array length call.
            if(sq_type(proto->_sharedstate->_array_len_closure) != OT_NATIVECLOSURE ||
                !_nativeclosure(proto->_sharedstate->_array_len_closure)->IsLengthFor(OT_ARRAY))
                return SQ_JIT_NATIVE_GUARD_FAILED;
            // Fall through to the same live type/index/bounds checks.
        case SQ_JIT_NATIVE_FIELD_ARRAY_DYNAMIC_ACCESSOR:
            if(sq_type(value) != OT_ARRAY || native->_index_slot < 0 ||
                native->_index_slot >= MAX_FUNC_STACKSIZE ||
                sq_type(stack[native->_index_slot]) != OT_INTEGER ||
                !_array(value)->Get(_integer(stack[native->_index_slot]), *outres)) {
                return SQ_JIT_NATIVE_GUARD_FAILED;
            }
            if(native->_native_kind == SQ_JIT_NATIVE_FIELD_ARRAY_CHECKED_ACCESSOR) {
                SQJitContext &ctx = sqjit_context(proto->_sharedstate);
                if(ctx.active_vm) ctx.active_vm->temp_reg.Null();
            }
            return SQ_JIT_NATIVE_RETURNED;
        case SQ_JIT_NATIVE_FIELD_ARRAY_CHECKED_SETTER:
        case SQ_JIT_NATIVE_FIELD_ARRAY_CHECKED_FLOAT_SETTER: {
            if(sq_type(proto->_sharedstate->_array_len_closure) != OT_NATIVECLOSURE ||
                !_nativeclosure(proto->_sharedstate->_array_len_closure)->IsLengthFor(OT_ARRAY) ||
                sq_type(value) != OT_ARRAY || native->_index_slot < 0 ||
                native->_index_slot >= MAX_FUNC_STACKSIZE ||
                sq_type(stack[native->_index_slot]) != OT_INTEGER) {
                return SQ_JIT_NATIVE_GUARD_FAILED;
            }
            SQInteger idx = _integer(stack[native->_index_slot]);
            SQArray *arr = _array(value);
            if(idx < 0 || (SQUnsignedInteger)idx >= (SQUnsignedInteger)arr->Size()) {
                return SQ_JIT_NATIVE_GUARD_FAILED;
            }
            SQObjectPtr assigned;
            if(native->_native_kind == SQ_JIT_NATIVE_FIELD_ARRAY_CHECKED_FLOAT_SETTER) {
                if(native->_array_index < 0 || native->_array_index >= proto->_nliterals ||
                    sqjit_number_conversion_guard(closure, &proto->_literals[native->_array_index]) != SQ_JIT_NATIVE_RETURNED) {
                    return SQ_JIT_NATIVE_GUARD_FAILED;
                }
                if(sq_type(stack[2]) == OT_FLOAT) assigned = stack[2];
                else if(sq_type(stack[2]) == OT_INTEGER) assigned = (SQFloat)_integer(stack[2]);
                else return SQ_JIT_NATIVE_GUARD_FAILED;
            }
            else {
                assigned = stack[2];
            }
            SQJitContext &ctx = sqjit_context(proto->_sharedstate);
            if(!SQJitWriteLog::CanReleaseInContext(ctx, arr->_values[idx])) {
                return SQ_JIT_NATIVE_GUARD_FAILED;
            }
            arr->Set(idx, assigned);
            if(ctx.active_vm) ctx.active_vm->temp_reg.Null();
            if(native->_return_slot >= 0) *outres = assigned;
            else outres->Null();
            return SQ_JIT_NATIVE_RETURNED;
        }
        case SQ_JIT_NATIVE_FIELD_ARRAY_LEN_ACCESSOR:
            if(sq_type(proto->_sharedstate->_array_len_closure) != OT_NATIVECLOSURE ||
                !_nativeclosure(proto->_sharedstate->_array_len_closure)->IsLengthFor(OT_ARRAY) ||
                sq_type(value) != OT_ARRAY) {
                return SQ_JIT_NATIVE_GUARD_FAILED;
            }
            *outres = _array(value)->Size();
            return SQ_JIT_NATIVE_RETURNED;
        default:
            return SQ_JIT_NATIVE_GUARD_FAILED;
    }
}

static SQInteger sqjit_next_effective_ip(SQFunctionProto *proto, SQInteger ip)
{
    while(proto && ip < proto->_ninstructions &&
        proto->_instructions[ip].op == _OP_LINE) {
        ip++;
    }
    return ip;
}

static bool sqjit_return_matches_slot(const SQInstruction &inst, SQInteger slot)
{
    return inst.op == _OP_RETURN && inst._arg0 != 0xFF && inst._arg1 == slot;
}

static bool sqjit_return_matches_null(const SQInstruction &inst)
{
    return inst.op == _OP_RETURN && inst._arg0 == 0xFF;
}

static SQInteger sqjit_native_loadint_value(const SQInstruction &inst)
{
#ifndef _SQ64
    return (SQInteger)inst._arg1;
#else
    return (SQInteger)((SQInt32)inst._arg1);
#endif
}

static SQInteger sqjit_native_signed_arg1(const SQInstruction &inst)
{
    return (SQInteger)((SQInt32)inst._arg1);
}

static SQInteger sqjit_native_branch_target(SQInteger ip, const SQInstruction &inst)
{
    return ip + 1 + sqjit_native_signed_arg1(inst);
}

static bool sqjit_literal_is_string(SQFunctionProto *proto, SQInteger literal_index,
    const SQChar *value)
{
    return proto && value && literal_index >= 0 && literal_index < proto->_nliterals &&
        sq_type(proto->_literals[literal_index]) == OT_STRING &&
        scstrcmp(_stringval(proto->_literals[literal_index]), value) == 0;
}

static bool sqjit_native_is_loadint_value(const SQInstruction &inst,
    SQInteger slot, SQInteger value)
{
    return inst.op == _OP_LOADINT && inst._arg0 == slot &&
        sqjit_native_loadint_value(inst) == value;
}

static bool sqjit_numeric_compare(CmpOP op, const SQObjectPtr &left,
    const SQObjectPtr &right, bool &out)
{
    if(!sq_isnumeric(left) || !sq_isnumeric(right)) {
        return false;
    }

    if(sq_type(left) == OT_INTEGER && sq_type(right) == OT_INTEGER) {
        SQInteger l = _integer(left);
        SQInteger r = _integer(right);
        switch(op) {
            case CMP_G: out = l > r; return true;
            case CMP_GE: out = l >= r; return true;
            case CMP_L: out = l < r; return true;
            case CMP_LE: out = l <= r; return true;
            default: return false;
        }
    }

    SQFloat l = tofloat(left);
    SQFloat r = tofloat(right);
    bool equal = sq_type(left) == sq_type(right) ? _rawval(left) == _rawval(right) : l == r;
    switch(op) {
        case CMP_G: out = !equal && !(l < r); return true;
        case CMP_GE: out = !(l < r); return true;
        case CMP_L: out = l < r; return true;
        case CMP_LE: out = equal || l < r; return true;
        default: return false;
    }
}

static SQInteger sqjit_numeric_entry(SQObjectPtr *stack, SQObjectPtr *outres,
    SQClosure *closure)
{
    if(!stack || !outres || !closure || !closure->_function ||
        !closure->_function->_jit || !closure->_function->_jit->_entry) {
        return SQ_JIT_NATIVE_GUARD_FAILED;
    }

    SQJitNative *native = closure->_function->_jit->_entry;
    bool selected = false;
    SQObjectPtr zero((SQInteger)0);
    switch((SQJitNativeKind)native->_native_kind) {
        case SQ_JIT_NATIVE_NUMERIC_ABS:
            if(!sq_isnumeric(stack[1]) ||
                !sqjit_numeric_compare(CMP_L, stack[1], zero, selected)) {
                return SQ_JIT_NATIVE_GUARD_FAILED;
            }
            if(!selected) {
                *outres = stack[1];
                return SQ_JIT_NATIVE_RETURNED;
            }
            if(sq_type(stack[1]) == OT_INTEGER) {
                *outres = (SQInteger)(0 - (SQUnsignedInteger)_integer(stack[1]));
                return SQ_JIT_NATIVE_RETURNED;
            }
            if(sq_type(stack[1]) == OT_FLOAT) {
                *outres = -_float(stack[1]);
                return SQ_JIT_NATIVE_RETURNED;
            }
            return SQ_JIT_NATIVE_GUARD_FAILED;
        case SQ_JIT_NATIVE_NUMERIC_MIN:
            if(!sqjit_numeric_compare(CMP_L, stack[1], stack[2], selected)) {
                return SQ_JIT_NATIVE_GUARD_FAILED;
            }
            *outres = selected ? stack[1] : stack[2];
            return SQ_JIT_NATIVE_RETURNED;
        case SQ_JIT_NATIVE_NUMERIC_MAX:
            if(!sqjit_numeric_compare(CMP_G, stack[1], stack[2], selected)) {
                return SQ_JIT_NATIVE_GUARD_FAILED;
            }
            *outres = selected ? stack[1] : stack[2];
            return SQ_JIT_NATIVE_RETURNED;
        case SQ_JIT_NATIVE_NUMERIC_CLAMP:
            if(!sqjit_numeric_compare(CMP_L, stack[1], stack[2], selected)) {
                return SQ_JIT_NATIVE_GUARD_FAILED;
            }
            if(selected) {
                *outres = stack[2];
                return SQ_JIT_NATIVE_RETURNED;
            }
            if(!sqjit_numeric_compare(CMP_G, stack[1], stack[3], selected)) {
                return SQ_JIT_NATIVE_GUARD_FAILED;
            }
            *outres = selected ? stack[3] : stack[1];
            return SQ_JIT_NATIVE_RETURNED;
        default:
            return SQ_JIT_NATIVE_GUARD_FAILED;
    }
}

bool sqjit_native_precheck(SQJitNative *native, SQObjectPtr *stack)
{
    if(!native || !stack) {
        return false;
    }

    switch((SQJitNativeKind)native->_native_kind) {
        case SQ_JIT_NATIVE_FIELD_ARRAY_CHECKED_ACCESSOR:
        case SQ_JIT_NATIVE_FIELD_ARRAY_DYNAMIC_ACCESSOR:
            return native->_index_slot >= 0 &&
                native->_index_slot < MAX_FUNC_STACKSIZE &&
                sq_type(stack[native->_index_slot]) == OT_INTEGER;
        case SQ_JIT_NATIVE_SETTER:
            if(native->_setter_count <= 0 ||
                native->_setter_count > SQ_JIT_NATIVE_MAX_SETTERS) {
                return false;
            }
            for(SQInteger n = 0; n < native->_setter_count; n++) {
                SQInteger index_slot = native->_setter_index_slots[n];
                if(index_slot >= 0 && (index_slot >= MAX_FUNC_STACKSIZE ||
                    sq_type(stack[index_slot]) != OT_INTEGER)) {
                    return false;
                }
            }
            return true;
        case SQ_JIT_NATIVE_NUMERIC_ABS:
            return sq_isnumeric(stack[1]);
        case SQ_JIT_NATIVE_NUMERIC_MIN:
        case SQ_JIT_NATIVE_NUMERIC_MAX:
            return sq_isnumeric(stack[1]) && sq_isnumeric(stack[2]);
        case SQ_JIT_NATIVE_NUMERIC_CLAMP:
            return sq_isnumeric(stack[1]) && sq_isnumeric(stack[2]) &&
                sq_isnumeric(stack[3]);
        default:
            return true;
    }
}

static bool sqjit_typeof_integer_guard_matches(SQFunctionProto *proto, SQInteger start_ip,
    SQInteger *index_slot, SQInteger *body_ip, SQInteger *fallback_ip)
{
    if(!proto || !index_slot || !body_ip || !fallback_ip) {
        return false;
    }

    SQInteger ip0 = sqjit_next_effective_ip(proto, start_ip);
    if(ip0 >= proto->_ninstructions || proto->_instructions[ip0].op != _OP_TYPEOF) {
        return false;
    }
    const SQInstruction &type_inst = proto->_instructions[ip0];
    if(type_inst._arg1 < 0 || type_inst._arg1 >= proto->_nparameters) {
        return false;
    }

    SQInteger ip1 = sqjit_next_effective_ip(proto, ip0 + 1);
    if(ip1 >= proto->_ninstructions || proto->_instructions[ip1].op != _OP_EQ) {
        return false;
    }
    const SQInstruction &eq_inst = proto->_instructions[ip1];
    if(eq_inst._arg2 != type_inst._arg0 ||
        !sqjit_literal_is_string(proto, eq_inst._arg1, _SC("integer"))) {
        return false;
    }

    SQInteger ip2 = sqjit_next_effective_ip(proto, ip1 + 1);
    if(ip2 >= proto->_ninstructions || proto->_instructions[ip2].op != _OP_JZ ||
        proto->_instructions[ip2]._arg0 != eq_inst._arg0) {
        return false;
    }

    SQInteger target_ip = ip2 + 1 + sqjit_native_signed_arg1(proto->_instructions[ip2]);
    SQInteger ip3 = sqjit_next_effective_ip(proto, ip2 + 1);
    if(ip3 >= proto->_ninstructions || target_ip <= ip3 ||
        target_ip >= proto->_ninstructions) {
        return false;
    }

    *index_slot = type_inst._arg1;
    *body_ip = ip3;
    *fallback_ip = target_ip;
    return true;
}

static bool sqjit_tail_is_throw_null(SQFunctionProto *proto, SQInteger ip)
{
    ip = sqjit_next_effective_ip(proto, ip);
    if(!proto || ip >= proto->_ninstructions ||
        proto->_instructions[ip].op != _OP_LOADNULLS) {
        return false;
    }
    ip = sqjit_next_effective_ip(proto, ip + 1);
    if(ip >= proto->_ninstructions || proto->_instructions[ip].op != _OP_THROW) {
        return false;
    }
    for(ip = sqjit_next_effective_ip(proto, ip + 1); ip < proto->_ninstructions;
        ip = sqjit_next_effective_ip(proto, ip + 1)) {
        if(!sqjit_return_matches_null(proto->_instructions[ip])) {
            return false;
        }
    }
    return true;
}

static bool sqjit_tail_is_only_null_returns(SQFunctionProto *proto, SQInteger ip)
{
    if(!proto) {
        return false;
    }
    for(ip = sqjit_next_effective_ip(proto, ip); ip < proto->_ninstructions;
        ip = sqjit_next_effective_ip(proto, ip + 1)) {
        if(!sqjit_return_matches_null(proto->_instructions[ip])) {
            return false;
        }
    }
    return true;
}

static bool sqjit_compile_numeric_select_proto(SQFunctionProto *proto,
    SQJitNative *native)
{
    if(!proto || !native || proto->_varparams || proto->_ndefaultparams != 0 ||
        proto->_bgenerator || proto->_ninstructions <= 0 ||
        proto->_ninstructions > 16) {
        return false;
    }

    auto set_numeric_native = [&](SQJitNativeKind kind) -> bool {
        native->_native_kind = kind;
        native->_base_slot = -1;
        native->_field_literal_index = -1;
        native->_array_index = -1;
        native->_index_slot = -1;
        native->_code.SetStub((void *)sqjit_numeric_entry);
        return true;
    };

#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
    // A compare followed by an immediate return can use the same numeric
    // selector as a ternary. Preserve operand order and the exact argument
    // returned on ties (including its numeric tag).
    auto returns_if = [&](SQInteger test, SQInteger arm, SQInteger next,
                          CmpOP cmp, SQInteger rhs, SQInteger result) {
        const auto &branch = proto->_instructions[test];
        const SQInteger target = sqjit_native_branch_target(test, branch);
        return branch.op == _OP_JCMP && branch._arg2 == 1 && branch._arg0 == rhs &&
            branch._arg3 == cmp && target > arm && target <= next &&
            sqjit_return_matches_slot(proto->_instructions[arm], result);
    };
#endif

    if(proto->_nparameters == 2) {
        SQInteger ip0 = sqjit_next_effective_ip(proto, 0);
        SQInteger ip1 = sqjit_next_effective_ip(proto, ip0 + 1);
        SQInteger ip2 = sqjit_next_effective_ip(proto, ip1 + 1);
        SQInteger ip3 = sqjit_next_effective_ip(proto, ip2 + 1);
        SQInteger ip4 = sqjit_next_effective_ip(proto, ip3 + 1);
        SQInteger ip5 = sqjit_next_effective_ip(proto, ip4 + 1);
        if(ip5 < proto->_ninstructions &&
            proto->_instructions[ip0]._arg0 != 1 &&
            sqjit_native_is_loadint_value(proto->_instructions[ip0],
                proto->_instructions[ip0]._arg0, 0) &&
            proto->_instructions[ip1].op == _OP_JCMP &&
            proto->_instructions[ip1]._arg0 == proto->_instructions[ip0]._arg0 &&
            proto->_instructions[ip1]._arg2 == 1 &&
            proto->_instructions[ip1]._arg3 == CMP_L &&
            sqjit_native_branch_target(ip1, proto->_instructions[ip1]) == ip4 &&
            proto->_instructions[ip2].op == _OP_NEG &&
            proto->_instructions[ip2]._arg1 == 1 &&
            proto->_instructions[ip3].op == _OP_JMP &&
            sqjit_native_branch_target(ip3, proto->_instructions[ip3]) == ip5 &&
            proto->_instructions[ip4].op == _OP_MOVE &&
            proto->_instructions[ip4]._arg0 == proto->_instructions[ip2]._arg0 &&
            proto->_instructions[ip4]._arg1 == 1 &&
            sqjit_return_matches_slot(proto->_instructions[ip5],
                proto->_instructions[ip2]._arg0) &&
            sqjit_tail_is_only_null_returns(proto, ip5 + 1)) {
            return set_numeric_native(SQ_JIT_NATIVE_NUMERIC_ABS);
        }
    }

    if(proto->_nparameters == 3) {
        SQInteger ip0 = sqjit_next_effective_ip(proto, 0);
        SQInteger ip1 = sqjit_next_effective_ip(proto, ip0 + 1);
        SQInteger ip2 = sqjit_next_effective_ip(proto, ip1 + 1);
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
        if(ip2 < proto->_ninstructions && proto->_stacksize >= proto->_nparameters &&
            sqjit_return_matches_slot(proto->_instructions[ip2], 2) &&
            sqjit_tail_is_only_null_returns(proto, ip2 + 1)) {
            if(returns_if(ip0, ip1, ip2, CMP_L, 2, 1))
                return set_numeric_native(SQ_JIT_NATIVE_NUMERIC_MIN);
            if(returns_if(ip0, ip1, ip2, CMP_G, 2, 1))
                return set_numeric_native(SQ_JIT_NATIVE_NUMERIC_MAX);
        }
#endif
        SQInteger ip3 = sqjit_next_effective_ip(proto, ip2 + 1);
        SQInteger ip4 = sqjit_next_effective_ip(proto, ip3 + 1);
        if(ip4 < proto->_ninstructions &&
            proto->_instructions[ip0].op == _OP_JCMP &&
            proto->_instructions[ip0]._arg0 == 2 &&
            proto->_instructions[ip0]._arg2 == 1 &&
            (proto->_instructions[ip0]._arg3 == CMP_L ||
            proto->_instructions[ip0]._arg3 == CMP_G) &&
            sqjit_native_branch_target(ip0, proto->_instructions[ip0]) == ip3 &&
            proto->_instructions[ip1].op == _OP_MOVE &&
            proto->_instructions[ip1]._arg1 == 1 &&
            proto->_instructions[ip2].op == _OP_JMP &&
            sqjit_native_branch_target(ip2, proto->_instructions[ip2]) == ip4 &&
            proto->_instructions[ip3].op == _OP_MOVE &&
            proto->_instructions[ip3]._arg0 == proto->_instructions[ip1]._arg0 &&
            proto->_instructions[ip3]._arg1 == 2 &&
            sqjit_return_matches_slot(proto->_instructions[ip4],
                proto->_instructions[ip1]._arg0) &&
            sqjit_tail_is_only_null_returns(proto, ip4 + 1)) {
            return set_numeric_native(
                proto->_instructions[ip0]._arg3 == CMP_L ?
                SQ_JIT_NATIVE_NUMERIC_MIN : SQ_JIT_NATIVE_NUMERIC_MAX);
        }
    }

    if(proto->_nparameters == 4) {
        SQInteger ip0 = sqjit_next_effective_ip(proto, 0);
        SQInteger ip1 = sqjit_next_effective_ip(proto, ip0 + 1);
        SQInteger ip2 = sqjit_next_effective_ip(proto, ip1 + 1);
        SQInteger ip3 = sqjit_next_effective_ip(proto, ip2 + 1);
        SQInteger ip4 = sqjit_next_effective_ip(proto, ip3 + 1);
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
        if(ip4 < proto->_ninstructions && proto->_stacksize >= proto->_nparameters &&
            returns_if(ip0, ip1, ip2, CMP_L, 2, 2) &&
            returns_if(ip2, ip3, ip4, CMP_G, 3, 3) &&
            sqjit_return_matches_slot(proto->_instructions[ip4], 1) &&
            sqjit_tail_is_only_null_returns(proto, ip4 + 1)) {
            return set_numeric_native(SQ_JIT_NATIVE_NUMERIC_CLAMP);
        }
#endif
        SQInteger ip5 = sqjit_next_effective_ip(proto, ip4 + 1);
        SQInteger ip6 = sqjit_next_effective_ip(proto, ip5 + 1);
        SQInteger ip7 = sqjit_next_effective_ip(proto, ip6 + 1);
        SQInteger ip8 = sqjit_next_effective_ip(proto, ip7 + 1);
        if(ip8 < proto->_ninstructions &&
            proto->_instructions[ip0].op == _OP_JCMP &&
            proto->_instructions[ip0]._arg0 == 2 &&
            proto->_instructions[ip0]._arg2 == 1 &&
            proto->_instructions[ip0]._arg3 == CMP_L &&
            sqjit_native_branch_target(ip0, proto->_instructions[ip0]) == ip3 &&
            proto->_instructions[ip1].op == _OP_MOVE &&
            proto->_instructions[ip1]._arg1 == 2 &&
            proto->_instructions[ip2].op == _OP_JMP &&
            sqjit_native_branch_target(ip2, proto->_instructions[ip2]) == ip8 &&
            proto->_instructions[ip3].op == _OP_JCMP &&
            proto->_instructions[ip3]._arg0 == 3 &&
            proto->_instructions[ip3]._arg2 == 1 &&
            proto->_instructions[ip3]._arg3 == CMP_G &&
            sqjit_native_branch_target(ip3, proto->_instructions[ip3]) == ip6 &&
            proto->_instructions[ip4].op == _OP_MOVE &&
            proto->_instructions[ip4]._arg1 == 3 &&
            proto->_instructions[ip5].op == _OP_JMP &&
            sqjit_native_branch_target(ip5, proto->_instructions[ip5]) == ip7 &&
            proto->_instructions[ip6].op == _OP_MOVE &&
            proto->_instructions[ip6]._arg0 == proto->_instructions[ip4]._arg0 &&
            proto->_instructions[ip6]._arg1 == 1 &&
            proto->_instructions[ip7].op == _OP_MOVE &&
            proto->_instructions[ip7]._arg0 == proto->_instructions[ip1]._arg0 &&
            proto->_instructions[ip7]._arg1 == proto->_instructions[ip4]._arg0 &&
            sqjit_return_matches_slot(proto->_instructions[ip8],
                proto->_instructions[ip1]._arg0) &&
            sqjit_tail_is_only_null_returns(proto, ip8 + 1)) {
            return set_numeric_native(SQ_JIT_NATIVE_NUMERIC_CLAMP);
        }
    }

    return false;
}

static bool sqjit_compile_accessor_proto(SQFunctionProto *proto, SQObjectPtr *entry, SQJitNative *native)
{
    if(!proto || !native || proto->_nparameters < 1 || proto->_varparams ||
        proto->_ndefaultparams != 0 || proto->_ninstructions <= 0 ||
        proto->_ninstructions > 16 || proto->_bgenerator) {
        return false;
    }

    SQInteger ip0 = sqjit_next_effective_ip(proto, 0);
    if(ip0 >= proto->_ninstructions || proto->_instructions[ip0].op != _OP_GETK) {
        return false;
    }
    const SQInstruction &field_get = proto->_instructions[ip0];
    if(field_get._arg1 < 0 || field_get._arg1 >= proto->_nliterals ||
        field_get._arg2 < 0 || field_get._arg2 >= proto->_nparameters ||
        sq_type(proto->_literals[field_get._arg1]) != OT_STRING) {
        return false;
    }

    SQInteger ip1 = sqjit_next_effective_ip(proto, ip0 + 1);
    if(ip1 >= proto->_ninstructions) {
        return false;
    }
    const SQInstruction &second = proto->_instructions[ip1];
    if(sqjit_return_matches_slot(second, field_get._arg0)) {
        native->_native_kind = SQ_JIT_NATIVE_FIELD_ACCESSOR;
        native->_base_slot = field_get._arg2;
        native->_field_literal_index = field_get._arg1;
        native->_code.SetStub((void *)sqjit_accessor_entry);
        return true;
    }

    // The remaining stubs require an array field. Give the backend a chance
    // to lower string indexing when that is the receiver we actually saw.
    SQObjectPtr *field = entry ? sq_member_raw_slot(entry[field_get._arg2], proto->_literals[field_get._arg1]) : NULL;
    if(field && sq_type(*field) == OT_STRING) return false;

    SQInteger value_slot = -1;
    SQInteger array_index = -1;
    SQInteger index_slot = -1;
    SQInteger access_ip = ip1;
    SQJitNativeKind kind = SQ_JIT_NATIVE_RAW_CODE;
    // Integer subscripts are emitted as LOADINT + GET, rather than GETK.
    // Accept that spelling too, but only when the load preserves the owner.
    if(second.op == _OP_LOADINT && second._arg0 != field_get._arg0) {
        SQInteger read_ip = sqjit_next_effective_ip(proto, ip1 + 1);
        SQInteger return_ip = sqjit_next_effective_ip(proto, read_ip + 1);
        if(read_ip < proto->_ninstructions && return_ip < proto->_ninstructions) {
            const SQInstruction &read = proto->_instructions[read_ip];
            if(read.op == _OP_GET && read._arg1 == field_get._arg0 &&
                read._arg2 == second._arg0 &&
                sqjit_return_matches_slot(proto->_instructions[return_ip], read._arg0)) {
                native->_native_kind = SQ_JIT_NATIVE_FIELD_ARRAY_CONST_ACCESSOR;
                native->_base_slot = field_get._arg2;
                native->_field_literal_index = field_get._arg1;
                native->_array_index = sqjit_native_loadint_value(second);
                native->_index_slot = -1;
                native->_code.SetStub((void *)sqjit_accessor_entry);
                return true;
            }
        }
    }
    if(second.op == _OP_PREPCALLK && second._arg0 == field_get._arg0 &&
        second._arg2 == field_get._arg0 &&
        second._arg1 >= 0 && second._arg1 < proto->_nliterals &&
        sq_type(proto->_literals[second._arg1]) == OT_STRING &&
        scstrcmp(_stringval(proto->_literals[second._arg1]), _SC("len")) == 0) {
        SQInteger ip2 = sqjit_next_effective_ip(proto, ip1 + 1);
        if(ip2 >= proto->_ninstructions ||
            (proto->_instructions[ip2].op != _OP_CALL &&
            proto->_instructions[ip2].op != _OP_TAILCALL) ||
            proto->_instructions[ip2]._arg1 != field_get._arg0 ||
            proto->_instructions[ip2]._arg2 != second._arg3 ||
            proto->_instructions[ip2]._arg3 != 1) {
            return false;
        }
        SQInteger ip3 = sqjit_next_effective_ip(proto, ip2 + 1);
        if(ip3 >= proto->_ninstructions ||
            !sqjit_return_matches_slot(proto->_instructions[ip3], proto->_instructions[ip2]._arg0)) {
            return false;
        }
        native->_native_kind = SQ_JIT_NATIVE_FIELD_ARRAY_LEN_ACCESSOR;
        native->_base_slot = field_get._arg2;
        native->_field_literal_index = field_get._arg1;
        native->_array_index = -1;
        native->_index_slot = -1;
        native->_code.SetStub((void *)sqjit_accessor_entry);
        return true;
    }

    if(second.op == _OP_LOADINT && second._arg0 != field_get._arg0 &&
        sqjit_native_loadint_value(second) >= 0) {
        access_ip = sqjit_next_effective_ip(proto,ip1+1);
        if(access_ip >= proto->_ninstructions) return false;
        const SQInstruction &read = proto->_instructions[access_ip];
        if(read.op != _OP_GET || read._arg1 != field_get._arg0 || read._arg2 != second._arg0)
            return false;
        value_slot = read._arg0;
        array_index = sqjit_native_loadint_value(second);
        kind = SQ_JIT_NATIVE_FIELD_ARRAY_CONST_ACCESSOR;
    }
    else if(second.op == _OP_GETK && second._arg2 == field_get._arg0 &&
        second._arg1 >= 0 && second._arg1 < proto->_nliterals &&
        sq_type(proto->_literals[second._arg1]) == OT_INTEGER) {
        value_slot = second._arg0;
        array_index = _integer(proto->_literals[second._arg1]);
        kind = SQ_JIT_NATIVE_FIELD_ARRAY_CONST_ACCESSOR;
    }
    else if(second.op == _OP_GET && second._arg1 == field_get._arg0 &&
        second._arg2 != field_get._arg0 &&
        second._arg2 >= 0 && second._arg2 < proto->_nparameters) {
        value_slot = second._arg0;
        index_slot = second._arg2;
        kind = SQ_JIT_NATIVE_FIELD_ARRAY_DYNAMIC_ACCESSOR;
    }
    else {
        return false;
    }

    SQInteger ip2 = sqjit_next_effective_ip(proto, access_ip + 1);
    if(ip2 >= proto->_ninstructions ||
        !sqjit_return_matches_slot(proto->_instructions[ip2], value_slot)) {
        return false;
    }

    native->_native_kind = kind;
    native->_base_slot = field_get._arg2;
    native->_field_literal_index = field_get._arg1;
    native->_array_index = array_index;
    native->_index_slot = index_slot;
    native->_code.SetStub((void *)sqjit_accessor_entry);
    return true;
}

static bool sqjit_compile_guarded_accessor_proto(SQFunctionProto *proto, SQJitNative *native)
{
    if(!proto || !native || proto->_nparameters < 2 || proto->_varparams ||
        proto->_ndefaultparams != 0 || proto->_ninstructions <= 0 ||
        proto->_ninstructions > 16 || proto->_bgenerator) {
        return false;
    }

    SQInteger index_slot = -1;
    SQInteger body_ip = -1;
    SQInteger fallback_ip = -1;
    if(!sqjit_typeof_integer_guard_matches(proto, 0, &index_slot, &body_ip,
        &fallback_ip)) {
        return false;
    }

    const SQInstruction &field_get = proto->_instructions[body_ip];
    if(field_get.op != _OP_GETK || field_get._arg0 == index_slot || field_get._arg1 < 0 ||
        field_get._arg1 >= proto->_nliterals || field_get._arg2 < 0 ||
        field_get._arg2 >= proto->_nparameters ||
        sq_type(proto->_literals[field_get._arg1]) != OT_STRING) {
        return false;
    }

    SQInteger read_ip = sqjit_next_effective_ip(proto, body_ip + 1);
    if(read_ip >= proto->_ninstructions || proto->_instructions[read_ip].op != _OP_GET ||
        proto->_instructions[read_ip]._arg1 != field_get._arg0 ||
        proto->_instructions[read_ip]._arg2 != index_slot) {
        return false;
    }
    SQInteger return_ip = sqjit_next_effective_ip(proto, read_ip + 1);
    if(return_ip >= proto->_ninstructions ||
        !sqjit_return_matches_slot(proto->_instructions[return_ip],
            proto->_instructions[read_ip]._arg0) ||
        !sqjit_tail_is_throw_null(proto, fallback_ip)) {
        return false;
    }

    native->_native_kind = SQ_JIT_NATIVE_FIELD_ARRAY_DYNAMIC_ACCESSOR;
    native->_base_slot = field_get._arg2;
    native->_field_literal_index = field_get._arg1;
    native->_array_index = -1;
    native->_index_slot = index_slot;
    native->_code.SetStub((void *)sqjit_accessor_entry);
    return true;
}

// Prove a read-only accessor's successful path under the entry guard:
// receiver.field is an array and 0 <= integer index < its current length.
// This folds type/range checks without depending on names, error strings or
// a particular arrangement of if/and/or bytecode. Any other work rejects the
// proof. A failed runtime guard executes the original body, including errors.
static bool sqjit_compile_checked_accessor_proto(SQFunctionProto *proto, SQJitNative *native)
{
    if(!proto || !native || proto->_nparameters != 2 || proto->_varparams ||
        proto->_ndefaultparams || proto->_noutervalues || proto->_bgenerator ||
        proto->_stacksize < 2 || proto->_stacksize > MAX_FUNC_STACKSIZE ||
        proto->_ninstructions <= 0 || proto->_ninstructions > 96) return false;
    SQBytecodeAnalysis analysis;
    if(!analysis.Build(proto->_instructions,proto->_ninstructions,proto->_stacksize)) return false;
    enum Kind { Unknown, Receiver, Index, IntegerType, Zero, Boolean, Array, Length, Element, LenCall };
    struct Value {
        Kind kind; bool flag;
        Value(Kind k = Unknown, bool b = false) : kind(k), flag(b) {}
    };
    std::vector<Value> slots(proto->_stacksize);
    slots[0]=Value(Receiver); slots[1]=Value(Index);
    SQInteger field=-1;
    auto literal = [&](SQInteger n) -> Value {
        if(n<0 || n>=proto->_nliterals) return Value();
        const SQObjectPtr &v=proto->_literals[n];
        if(sq_type(v)==OT_INTEGER && _integer(v)==0) return Value(Zero);
        if(sq_type(v)==OT_BOOL) return Value(Boolean,_integer(v)!=0);
        if(sqjit_literal_is_string(proto,n,_SC("integer"))) return Value(IntegerType);
        return Value();
    };
    auto comparison = [&](Value left, Value right, CmpOP op, bool &result) -> bool {
        if((left.kind==Index && right.kind==Zero) || (left.kind==Length && right.kind==Index)) {
            if(left.kind==Index && op==CMP_GE) {result=true;return true;}
            if(left.kind==Index && op==CMP_L) {result=false;return true;}
            if(left.kind==Length && op==CMP_G) {result=true;return true;}
            if(left.kind==Length && op==CMP_LE) {result=false;return true;}
        }
        if((left.kind==Index && right.kind==Length) || (left.kind==Zero && right.kind==Index)) {
            if(left.kind==Index && op==CMP_L) {result=true;return true;}
            if(left.kind==Index && op==CMP_GE) {result=false;return true;}
            if(left.kind==Zero && op==CMP_LE) {result=true;return true;}
            if(left.kind==Zero && op==CMP_G) {result=false;return true;}
        }
        return false;
    };
    for(SQInteger ip=0;ip<proto->_ninstructions;) {
        const SQInstruction &i=proto->_instructions[ip];
        const SQBytecodeFacts &facts=analysis.facts[ip];
        if(!facts.valid || facts.writes.test(0) || facts.writes.test(1)) return false;
        SQInteger next=ip+1;
        switch(i.op) {
        case _OP_LINE: break;
        case _OP_LOAD: slots[i._arg0]=literal(i._arg1); break;
        case _OP_LOADINT: slots[i._arg0]=Value((SQInt32)i._arg1==0?Zero:Unknown); break;
        case _OP_LOADBOOL: slots[i._arg0]=Value(Boolean,i._arg1!=0); break;
        case _OP_MOVE: slots[i._arg0]=slots[i._arg1]; break;
        case _OP_TYPEOF:
            if(slots[i._arg1].kind!=Index) return false;
            slots[i._arg0]=Value(IntegerType); break;
        case _OP_EQ: case _OP_NE: {
            Value left=slots[i._arg2],right=i._arg3?literal(i._arg1):slots[i._arg1];
            bool equal;
            if(left.kind==IntegerType && right.kind==IntegerType) equal=true;
            else if(left.kind==Boolean && right.kind==Boolean) equal=left.flag==right.flag;
            else return false;
            slots[i._arg0]=Value(Boolean,i.op==_OP_EQ?equal:!equal); break;
        }
        case _OP_CMP: case _OP_JCMP: {
            bool result;
            if(!comparison(slots[i._arg2],slots[i.op==_OP_CMP?i._arg1:i._arg0],(CmpOP)i._arg3,result)) return false;
            if(i.op==_OP_CMP) slots[i._arg0]=Value(Boolean,result);
            else if(!result) next=facts.target;
            break;
        }
        case _OP_JZ:
            if(slots[i._arg0].kind!=Boolean) return false;
            if(!slots[i._arg0].flag) next=facts.target;
            break;
        case _OP_AND: case _OP_OR:
            if(slots[i._arg2].kind!=Boolean) return false;
            if(slots[i._arg2].flag==(i.op==_OP_OR)) {
                slots[i._arg0]=slots[i._arg2]; next=facts.target;
            }
            break;
        case _OP_JMP: next=facts.target; break;
        case _OP_GETK:
            if(slots[i._arg2].kind!=Receiver || i._arg1<0 || i._arg1>=proto->_nliterals ||
                sq_type(proto->_literals[i._arg1])!=OT_STRING) return false;
            if(field>=0 && _string(proto->_literals[field])!=_string(proto->_literals[i._arg1])) return false;
            field=i._arg1; slots[i._arg0]=Value(Array); break;
        case _OP_PREPCALLK:
            if(slots[i._arg2].kind!=Array || i._arg0==i._arg3 ||
                !sqjit_literal_is_string(proto,i._arg1,_SC("len"))) return false;
            slots[i._arg3]=Value(Array); slots[i._arg0]=Value(LenCall); break;
        case _OP_CALL:
            if(i._arg3!=1 || i._arg0==255 || slots[i._arg1].kind!=LenCall || slots[i._arg2].kind!=Array) return false;
            slots[i._arg0]=Value(Length); break;
        case _OP_GET:
            if(slots[i._arg1].kind!=Array || slots[i._arg2].kind!=Index) return false;
            slots[i._arg0]=Value(Element); break;
        case _OP_RETURN:
            if(i._arg0==255 || slots[i._arg1].kind!=Element || field<0) return false;
            native->_native_kind=SQ_JIT_NATIVE_FIELD_ARRAY_CHECKED_ACCESSOR;
            native->_base_slot=0; native->_field_literal_index=field;
            native->_array_index=-1; native->_index_slot=1;
            native->_code.SetStub((void *)sqjit_accessor_entry);
            return true;
        default: return false;
        }
        if(next<=ip || next>=proto->_ninstructions) return false;
        ip=next;
    }
    return false;
}

static bool sqjit_compile_checked_setter_proto(SQFunctionProto *proto, SQJitNative *native)
{
    if(!proto || !native || proto->_nparameters != 3 || proto->_varparams ||
        proto->_ndefaultparams || proto->_noutervalues || proto->_bgenerator ||
        proto->_stacksize < 3 || proto->_stacksize > MAX_FUNC_STACKSIZE ||
        proto->_ninstructions <= 0 || proto->_ninstructions > 96) return false;
    SQBytecodeAnalysis analysis;
    if(!analysis.Build(proto->_instructions, proto->_ninstructions, proto->_stacksize)) return false;
    enum Kind { Unknown, Receiver, Index, Assigned, FloatAssigned, IntegerType, Zero, Boolean, Array, Length, LenCall, ToFloatCall };
    struct Value {
        Kind kind; bool flag;
        Value(Kind k = Unknown, bool b = false) : kind(k), flag(b) {}
    };
    std::vector<Value> slots(proto->_stacksize);
    slots[0] = Value(Receiver); slots[1] = Value(Index); slots[2] = Value(Assigned);
    SQInteger field = -1, tofloat_lit = -1;
    bool did_set = false, stored_float = false;
    auto literal = [&](SQInteger n) -> Value {
        if(n < 0 || n >= proto->_nliterals) return Value();
        const SQObjectPtr &v = proto->_literals[n];
        if(sq_type(v) == OT_INTEGER && _integer(v) == 0) return Value(Zero);
        if(sq_type(v) == OT_BOOL) return Value(Boolean, _integer(v) != 0);
        if(sqjit_literal_is_string(proto, n, _SC("integer"))) return Value(IntegerType);
        return Value();
    };
    auto comparison = [&](Value left, Value right, CmpOP op, bool &result) -> bool {
        if((left.kind == Index && right.kind == Zero) || (left.kind == Length && right.kind == Index)) {
            if(left.kind == Index && op == CMP_GE) { result = true; return true; }
            if(left.kind == Index && op == CMP_L) { result = false; return true; }
            if(left.kind == Length && op == CMP_G) { result = true; return true; }
            if(left.kind == Length && op == CMP_LE) { result = false; return true; }
        }
        if((left.kind == Index && right.kind == Length) || (left.kind == Zero && right.kind == Index)) {
            if(left.kind == Index && op == CMP_L) { result = true; return true; }
            if(left.kind == Index && op == CMP_GE) { result = false; return true; }
            if(left.kind == Zero && op == CMP_LE) { result = true; return true; }
            if(left.kind == Zero && op == CMP_G) { result = false; return true; }
        }
        return false;
    };
    for(SQInteger ip = 0; ip < proto->_ninstructions;) {
        const SQInstruction &i = proto->_instructions[ip];
        const SQBytecodeFacts &facts = analysis.facts[ip];
        if(!facts.valid || facts.writes.test(0) || facts.writes.test(1) || facts.writes.test(2)) return false;
        SQInteger next = ip + 1;
        switch(i.op) {
        case _OP_LINE: break;
        case _OP_LOAD: slots[i._arg0] = literal(i._arg1); break;
        case _OP_LOADINT: slots[i._arg0] = Value((SQInt32)i._arg1 == 0 ? Zero : Unknown); break;
        case _OP_LOADBOOL: slots[i._arg0] = Value(Boolean, i._arg1 != 0); break;
        case _OP_MOVE: slots[i._arg0] = slots[i._arg1]; break;
        case _OP_TYPEOF:
            if(slots[i._arg1].kind != Index) return false;
            slots[i._arg0] = Value(IntegerType); break;
        case _OP_EQ: case _OP_NE: {
            Value left = slots[i._arg2], right = i._arg3 ? literal(i._arg1) : slots[i._arg1];
            bool equal;
            if(left.kind == IntegerType && right.kind == IntegerType) equal = true;
            else if(left.kind == Boolean && right.kind == Boolean) equal = left.flag == right.flag;
            else return false;
            slots[i._arg0] = Value(Boolean, i.op == _OP_EQ ? equal : !equal); break;
        }
        case _OP_CMP: case _OP_JCMP: {
            bool result;
            if(!comparison(slots[i._arg2], slots[i.op == _OP_CMP ? i._arg1 : i._arg0], (CmpOP)i._arg3, result)) return false;
            if(i.op == _OP_CMP) slots[i._arg0] = Value(Boolean, result);
            else if(!result) next = facts.target;
            break;
        }
        case _OP_JZ:
            if(slots[i._arg0].kind != Boolean) return false;
            if(!slots[i._arg0].flag) next = facts.target;
            break;
        case _OP_AND: case _OP_OR:
            if(slots[i._arg2].kind != Boolean) return false;
            if(slots[i._arg2].flag == (i.op == _OP_OR)) {
                slots[i._arg0] = slots[i._arg2]; next = facts.target;
            }
            break;
        case _OP_JMP: next = facts.target; break;
        case _OP_GETK:
            if(slots[i._arg2].kind != Receiver || i._arg1 < 0 || i._arg1 >= proto->_nliterals ||
                sq_type(proto->_literals[i._arg1]) != OT_STRING) return false;
            if(field >= 0 && _string(proto->_literals[field]) != _string(proto->_literals[i._arg1])) return false;
            field = i._arg1; slots[i._arg0] = Value(Array); break;
        case _OP_PREPCALLK:
            if(i._arg0 == i._arg3) return false;
            if(slots[i._arg2].kind == Array && sqjit_literal_is_string(proto, i._arg1, _SC("len"))) {
                slots[i._arg3] = Value(Array); slots[i._arg0] = Value(LenCall); break;
            }
            if(slots[i._arg2].kind == Assigned && sqjit_literal_is_string(proto, i._arg1, _SC("tofloat"))) {
                tofloat_lit = i._arg1;
                slots[i._arg3] = Value(Assigned); slots[i._arg0] = Value(ToFloatCall); break;
            }
            return false;
        case _OP_CALL:
            if(i._arg3 != 1 || i._arg0 == 255) return false;
            if(slots[i._arg1].kind == LenCall && slots[i._arg2].kind == Array) {
                slots[i._arg0] = Value(Length); break;
            }
            if(slots[i._arg1].kind == ToFloatCall && slots[i._arg2].kind == Assigned) {
                slots[i._arg0] = Value(FloatAssigned); break;
            }
            return false;
        case _OP_SET:
            if(did_set || slots[i._arg1].kind != Array || slots[i._arg2].kind != Index) return false;
            if(slots[i._arg3].kind == FloatAssigned) stored_float = true;
            else if(slots[i._arg3].kind != Assigned) return false;
            did_set = true;
            if(i._arg0 != 255) slots[i._arg0] = slots[i._arg3];
            break;
        case _OP_RETURN:
            if(!did_set || field < 0) return false;
            if(i._arg0 == 255) native->_return_slot = -1;
            else if((stored_float && slots[i._arg1].kind == FloatAssigned) ||
                    (!stored_float && slots[i._arg1].kind == Assigned)) native->_return_slot = 2;
            else return false;
            native->_native_kind = stored_float ? SQ_JIT_NATIVE_FIELD_ARRAY_CHECKED_FLOAT_SETTER
                                                : SQ_JIT_NATIVE_FIELD_ARRAY_CHECKED_SETTER;
            native->_base_slot = 0;
            native->_field_literal_index = field;
            native->_array_index = stored_float ? tofloat_lit : -1;
            native->_index_slot = 1;
            native->_code.SetStub((void *)sqjit_accessor_entry);
            return true;
        default: return false;
        }
        if(next <= ip || next >= proto->_ninstructions) return false;
        ip = next;
    }
    return false;
}

static void sqjit_native_record_setter(SQJitNative *native, SQInteger base_slot,
    SQInteger field_literal_index, SQInteger array_index, SQInteger index_slot,
    SQInteger value_slot)
{
    SQInteger setter_index = native->_setter_count++;
    native->_setter_base_slots[setter_index] = base_slot;
    native->_setter_field_literal_indices[setter_index] = field_literal_index;
    native->_setter_array_indices[setter_index] = array_index;
    native->_setter_index_slots[setter_index] = index_slot;
    native->_setter_value_slots[setter_index] = value_slot;
}

static bool sqjit_compile_setter_proto(SQFunctionProto *proto, SQJitNative *native)
{
    if(!proto || !native || proto->_nparameters < 1 || proto->_varparams ||
        proto->_ndefaultparams != 0 || proto->_ninstructions <= 0 ||
        proto->_ninstructions > 32 || proto->_bgenerator) {
        return false;
    }

    SQInteger literal_slot[MAX_FUNC_STACKSIZE];
    bool integer_slot_known[MAX_FUNC_STACKSIZE];
    SQInteger integer_slot_value[MAX_FUNC_STACKSIZE];
    SQInteger field_base_slot[MAX_FUNC_STACKSIZE];
    SQInteger field_literal_slot[MAX_FUNC_STACKSIZE];
    SQInteger param_alias_slot[MAX_FUNC_STACKSIZE];
    for(SQInteger n = 0; n < MAX_FUNC_STACKSIZE; n++) {
        literal_slot[n] = -1;
        integer_slot_known[n] = false;
        integer_slot_value[n] = 0;
        field_base_slot[n] = -1;
        field_literal_slot[n] = -1;
        param_alias_slot[n] = n < proto->_nparameters ? n : -1;
    }

    native->_setter_count = 0;
    native->_return_slot = -1;

    auto clear_slot = [&](SQInteger slot) {
        if(slot < 0 || slot >= MAX_FUNC_STACKSIZE) {
            return;
        }
        literal_slot[slot] = -1;
        integer_slot_known[slot] = false;
        integer_slot_value[slot] = 0;
        field_base_slot[slot] = -1;
        field_literal_slot[slot] = -1;
        param_alias_slot[slot] = -1;
    };

    auto load_literal_slot = [&](SQInteger slot, SQInteger literal_index) -> bool {
        if(slot < 0 || slot >= MAX_FUNC_STACKSIZE ||
            literal_index < 0 || literal_index >= proto->_nliterals) {
            return false;
        }
        clear_slot(slot);
        literal_slot[slot] = literal_index;
        if(sq_type(proto->_literals[literal_index]) == OT_INTEGER) {
            integer_slot_known[slot] = true;
            integer_slot_value[slot] = _integer(proto->_literals[literal_index]);
        }
        return true;
    };

    auto load_integer_slot = [&](SQInteger slot, SQInteger value) -> bool {
        if(slot < 0 || slot >= MAX_FUNC_STACKSIZE) {
            return false;
        }
        clear_slot(slot);
        integer_slot_known[slot] = true;
        integer_slot_value[slot] = value;
        return true;
    };

    for(SQInteger ip = 0; ip < proto->_ninstructions; ip++) {
        const SQInstruction &inst = proto->_instructions[ip];
        switch(inst.op) {
            case _OP_LINE:
                break;
            case _OP_LOAD:
                if(!load_literal_slot(inst._arg0, inst._arg1)) {
                    return false;
                }
                break;
            case _OP_DLOAD:
                if(!load_literal_slot(inst._arg0, inst._arg1) ||
                    !load_literal_slot(inst._arg2, inst._arg3)) {
                    return false;
                }
                break;
            case _OP_LOADINT:
                if(!load_integer_slot(inst._arg0, sqjit_native_loadint_value(inst))) {
                    return false;
                }
                break;
            case _OP_MOVE:
                if(inst._arg0 < 0 || inst._arg0 >= MAX_FUNC_STACKSIZE ||
                    inst._arg1 < 0 || inst._arg1 >= MAX_FUNC_STACKSIZE) {
                    return false;
                }
                literal_slot[inst._arg0] = literal_slot[inst._arg1];
                integer_slot_known[inst._arg0] = integer_slot_known[inst._arg1];
                integer_slot_value[inst._arg0] = integer_slot_value[inst._arg1];
                field_base_slot[inst._arg0] = field_base_slot[inst._arg1];
                field_literal_slot[inst._arg0] = field_literal_slot[inst._arg1];
                param_alias_slot[inst._arg0] = param_alias_slot[inst._arg1];
                break;
            case _OP_GETK:
                if(inst._arg0 < 0 || inst._arg0 >= MAX_FUNC_STACKSIZE ||
                    inst._arg1 < 0 || inst._arg1 >= proto->_nliterals ||
                    inst._arg2 < 0 || inst._arg2 >= MAX_FUNC_STACKSIZE ||
                    param_alias_slot[inst._arg2] < 0 ||
                    sq_type(proto->_literals[inst._arg1]) != OT_STRING) {
                    return false;
                }
                clear_slot(inst._arg0);
                field_base_slot[inst._arg0] = param_alias_slot[inst._arg2];
                field_literal_slot[inst._arg0] = inst._arg1;
                break;
            case _OP_GET: {
                if(inst._arg0 < 0 || inst._arg0 >= MAX_FUNC_STACKSIZE ||
                    inst._arg1 < 0 || inst._arg1 >= MAX_FUNC_STACKSIZE ||
                    inst._arg2 < 0 || inst._arg2 >= MAX_FUNC_STACKSIZE ||
                    param_alias_slot[inst._arg1] < 0) {
                    return false;
                }
                SQInteger literal_index = literal_slot[inst._arg2];
                if(literal_index < 0 || literal_index >= proto->_nliterals ||
                    sq_type(proto->_literals[literal_index]) != OT_STRING) {
                    return false;
                }
                clear_slot(inst._arg0);
                field_base_slot[inst._arg0] = param_alias_slot[inst._arg1];
                field_literal_slot[inst._arg0] = literal_index;
                break;
            }
            case _OP_SET: {
                if(native->_setter_count >= SQ_JIT_NATIVE_MAX_SETTERS ||
                    inst._arg1 < 0 || inst._arg1 >= MAX_FUNC_STACKSIZE ||
                    inst._arg2 < 0 || inst._arg2 >= MAX_FUNC_STACKSIZE ||
                    inst._arg3 < 0 || inst._arg3 >= MAX_FUNC_STACKSIZE ||
                    param_alias_slot[inst._arg3] < 0) {
                    return false;
                }
                SQInteger value_slot = param_alias_slot[inst._arg3];
                if(field_literal_slot[inst._arg1] >= 0) {
                    for(SQInteger m = 0; m < native->_setter_count; ++m) {
                        if(native->_setter_array_indices[m] < 0 && native->_setter_index_slots[m] < 0) {
                            return false;
                        }
                    }
                    SQInteger array_index = -1;
                    SQInteger index_slot = -1;
                    if(integer_slot_known[inst._arg2]) {
                        if(integer_slot_value[inst._arg2] < 0) {
                            return false;
                        }
                        array_index = integer_slot_value[inst._arg2];
                    }
                    else if(param_alias_slot[inst._arg2] >= 0) {
                        index_slot = param_alias_slot[inst._arg2];
                    }
                    else {
                        return false;
                    }
                    sqjit_native_record_setter(native, field_base_slot[inst._arg1],
                        field_literal_slot[inst._arg1], array_index, index_slot, value_slot);
                }
                else {
                    SQInteger base_slot = param_alias_slot[inst._arg1];
                    SQInteger key_literal_index = literal_slot[inst._arg2];
                    if(base_slot < 0 || key_literal_index < 0 ||
                        key_literal_index >= proto->_nliterals ||
                        sq_type(proto->_literals[key_literal_index]) != OT_STRING) {
                        return false;
                    }
                    sqjit_native_record_setter(native, base_slot, key_literal_index,
                        -1, -1, value_slot);
                    for(SQInteger k = 0; k < MAX_FUNC_STACKSIZE; k++) {
                        if(field_literal_slot[k] >= 0) {
                            field_base_slot[k] = -1;
                            field_literal_slot[k] = -1;
                        }
                    }
                }
                if(inst._arg0 >= 0 && inst._arg0 < MAX_FUNC_STACKSIZE) {
                    clear_slot(inst._arg0);
                }
                break;
            }
            case _OP_RETURN:
                if(native->_setter_count <= 0) {
                    return false;
                }
                if(sqjit_return_matches_null(inst)) {
                    native->_return_slot = -1;
                }
                else if(inst._arg0 != 0xFF && inst._arg1 >= 0 &&
                    inst._arg1 < MAX_FUNC_STACKSIZE && param_alias_slot[inst._arg1] >= 0) {
                    native->_return_slot = param_alias_slot[inst._arg1];
                }
                else {
                    return false;
                }
                for(SQInteger tail_ip = sqjit_next_effective_ip(proto, ip + 1);
                    tail_ip < proto->_ninstructions;
                    tail_ip = sqjit_next_effective_ip(proto, tail_ip + 1)) {
                    if(!sqjit_return_matches_null(proto->_instructions[tail_ip])) {
                        return false;
                    }
                }
                native->_native_kind = SQ_JIT_NATIVE_SETTER;
                native->_base_slot = 0;
                native->_field_literal_index = 0;
                native->_array_index = -1;
                native->_index_slot = -1;
                native->_code.SetStub((void *)sqjit_accessor_entry);
                return true;
            default:
                return false;
        }
    }

    return false;
}

static bool sqjit_compile_guarded_setter_proto(SQFunctionProto *proto, SQJitNative *native)
{
    if(!proto || !native || proto->_nparameters < 3 || proto->_varparams ||
        proto->_ndefaultparams != 0 || proto->_ninstructions <= 0 ||
        proto->_ninstructions > 16 || proto->_bgenerator) {
        return false;
    }

    SQInteger index_slot = -1;
    SQInteger body_ip = -1;
    SQInteger fallback_ip = -1;
    if(!sqjit_typeof_integer_guard_matches(proto, 0, &index_slot, &body_ip,
        &fallback_ip)) {
        return false;
    }

    const SQInstruction &field_get = proto->_instructions[body_ip];
    if(field_get.op != _OP_GETK || field_get._arg0 == index_slot || field_get._arg1 < 0 ||
        field_get._arg1 >= proto->_nliterals || field_get._arg2 < 0 ||
        field_get._arg2 >= proto->_nparameters ||
        sq_type(proto->_literals[field_get._arg1]) != OT_STRING) {
        return false;
    }

    SQInteger set_ip = sqjit_next_effective_ip(proto, body_ip + 1);
    if(set_ip >= proto->_ninstructions || proto->_instructions[set_ip].op != _OP_SET ||
        proto->_instructions[set_ip]._arg1 != field_get._arg0 ||
        proto->_instructions[set_ip]._arg2 != index_slot ||
        proto->_instructions[set_ip]._arg3 < 0 ||
        proto->_instructions[set_ip]._arg3 >= proto->_nparameters) {
        return false;
    }

    SQInteger return_ip = sqjit_next_effective_ip(proto, set_ip + 1);
    if(return_ip >= proto->_ninstructions ||
        !sqjit_return_matches_slot(proto->_instructions[return_ip],
            proto->_instructions[set_ip]._arg3) ||
        !sqjit_tail_is_throw_null(proto, fallback_ip)) {
        return false;
    }

    native->_native_kind = SQ_JIT_NATIVE_SETTER;
    native->_base_slot = 0;
    native->_field_literal_index = 0;
    native->_array_index = -1;
    native->_index_slot = -1;
    native->_setter_count = 0;
    sqjit_native_record_setter(native, field_get._arg2, field_get._arg1,
        -1, index_slot, proto->_instructions[set_ip]._arg3);
    native->_return_slot = proto->_instructions[set_ip]._arg3;
    native->_code.SetStub((void *)sqjit_accessor_entry);
    return true;
}

// A fluent collection method, e.g. rows.append([key, value]); return this.
// Check the live field and delegate before allocating or publishing anything.
// A failed guard must leave the ordinary bytecode free to run exactly once.
static SQInteger append_literal(SQObjectPtr *stack, SQObjectPtr *out, SQClosure *cl)
{
    if(!stack || !out || !cl || cl->_env) return SQ_JIT_NATIVE_GUARD_FAILED;
    auto *p = cl->_function;
    auto *ss = p->_sharedstate;
    auto &ctx = sqjit_context(ss);
    auto *vm = ctx.active_vm;
    SQJitCallWindow window{};
    if(!vm || ctx.active_logs || !SQJitCallWindow::Locate(vm, stack, window) ||
       window.live < p->_nparameters || window.capacity < p->_stacksize + MIN_STACK_OVERHEAD ||
       (vm->_openouters && vm->_openouters->_valptr >= stack))
        return SQ_JIT_NATIVE_GUARD_FAILED;

    const auto *c = p->_instructions;
    auto *field = sq_member_raw_slot(stack[0], p->_literals[c[0]._arg1]);
    if(!field || sq_type(*field) != OT_ARRAY) return SQ_JIT_NATIVE_GUARD_FAILED;
    const auto &method = _string(p->_literals[c[1]._arg1]) == _string(ss->_array_append_key) ?
        ss->_array_append_closure : ss->_array_push_closure;
    if(sq_type(method) != OT_NATIVECLOSURE || _nativeclosure(method)->_builtin != SQBuiltin::Append)
        return SQ_JIT_NATIVE_GUARD_FAILED;

    // GETK leaves the previous method register in temp_reg. PREPCALLK
    // overwrites the next slot, and NEWOBJ replaces the last slot.
    auto *scratch = stack + p->_nparameters;
    if(!SQJitWriteLog::CanDiscardScratch(ctx, scratch+1, 2))
        return SQ_JIT_NATIVE_GUARD_FAILED;
    if(window.live <= p->_stacksize && sq_type(stack[p->_stacksize]) != OT_NULL)
        return SQ_JIT_NATIVE_GUARD_FAILED;

    // A direct call borrows only the caller's live slots. A real frame
    // publishes all three, then Return clears those beyond the caller.
    _Swap(vm->temp_reg, scratch[0]);
    const auto live = window.live - p->_nparameters;
    if(live > 0) scratch[0] = method; else scratch[0].Null();
    if(live > 1) scratch[1] = *field; else scratch[1].Null();
    SQObjectPtr row(SQArray::Create(ss, 0));
    auto *values = _array(row);
    const SQInteger n = c[2]._arg1;
    values->Reserve(n);
    for(SQInteger i = 0; i < n; ++i) values->_values.push_back(stack[c[3+i]._arg1]);
    if(live > 2) scratch[2] = row; else scratch[2].Null();
    _array(*field)->Append(row);
    *out = stack[0];
    return SQ_JIT_NATIVE_RETURNED;
}

static bool compile_append_literal(SQFunctionProto *p, SQJitNative *native)
{
    if(!p || !native || !p->_sharedstate || p->_bgenerator || p->_varparams || p->_ndefaultparams ||
       p->_noutervalues || p->_nparameters < 1 || p->_stacksize != p->_nparameters + 3 || p->_ninstructions < 6)
        return false;
    const auto *c = p->_instructions;
    const SQInteger r = p->_nparameters, n = p->_ninstructions - 5;
    if(c[0].op != _OP_GETK || c[0]._arg0 != r || c[0]._arg2 != 0 ||
       c[1].op != _OP_PREPCALLK || c[1]._arg0 != r || c[1]._arg2 != r || c[1]._arg3 != r+1 ||
       c[2].op != _OP_NEWOBJ || c[2]._arg0 != r+2 || c[2]._arg1 != n || c[2]._arg3 != NOT_ARRAY)
        return false;
    for(int i = 0; i < 2; ++i) {
        const auto k = c[i]._arg1;
        if(k < 0 || k >= p->_nliterals || sq_type(p->_literals[k]) != OT_STRING) return false;
    }
    const auto *key = _string(p->_literals[c[1]._arg1]);
    if(key != _string(p->_sharedstate->_array_append_key) &&
       key != _string(p->_sharedstate->_array_push_key)) return false;
    for(SQInteger i = 0; i < n; ++i) {
        const auto &a = c[3+i];
        if(a.op != _OP_APPENDARRAY || a._arg0 != r+2 || a._arg2 != AAT_STACK ||
           a._arg1 < 0 || a._arg1 >= r) return false;
    }
    const auto &call = c[3+n], &ret = c[4+n];
    if(call.op != _OP_CALL || call._arg0 != 0xff || call._arg1 != r || call._arg2 != r+1 ||
       call._arg3 != 2 || ret.op != _OP_RETURN || ret._arg0 != 1 || ret._arg1 != 0) return false;
    native->_native_kind = SQ_JIT_NATIVE_APPEND_LITERAL;
    native->_stack_storage_slots = p->_stacksize;
    native->_stack_live_slots = r;
    native->_code.SetStub((void *)append_literal);
    return true;
}

// A common early return from a memoized function:
//   if (key in cache) return [clone] cache[key]
// An optional null check can initialize the captured table. Only a hit
// skips the frame unless the complete miss arm just returns null.
template<bool initialize, bool copy, bool nullable = false>
static SQInteger lookup_hit(SQObjectPtr *stack, SQObjectPtr *out, SQClosure *cl)
{
    if(!stack || !out || !cl || cl->_env) return SQ_JIT_NATIVE_GUARD_FAILED;
    auto *p = cl->_function;
    auto &ctx = sqjit_context(p->_sharedstate);
    auto *vm = ctx.active_vm;
    SQJitCallWindow window{};
    if(!vm || ctx.active_logs || !SQJitCallWindow::Locate(vm, stack, window) ||
       window.live < 2 || window.capacity < p->_stacksize + MIN_STACK_OVERHEAD ||
       (vm->_openouters && vm->_openouters->_valptr >= stack))
        return SQ_JIT_NATIVE_GUARD_FAILED;

    // Closures sharing one prototype can capture different tables. Never
    // retain a slot across calls, changes of table, deletion or resizing.
    const auto &outer = cl->_outervalues[p->_instructions[0]._arg1];
    if(sq_type(outer) != OT_OUTER || !_outer(outer)->_valptr) return SQ_JIT_NATIVE_GUARD_FAILED;
    const auto &cache = *_outer(outer)->_valptr;
    if(sq_type(cache) != OT_TABLE) return SQ_JIT_NATIVE_GUARD_FAILED;
    const auto *value = _table(cache)->GetRawSlot(stack[1]);
    if(!value ? !nullable : (sq_type(*value) == OT_WEAKREF || (copy && sq_type(*value) != OT_ARRAY)))
        return SQ_JIT_NATIVE_GUARD_FAILED;
    if(!SQJitWriteLog::CanDiscardScratch(ctx, stack + 2, (initialize || nullable) ? 2 : 1))
        return SQ_JIT_NATIVE_GUARD_FAILED;
    // LeaveFrame would clear the callee's dead slots through its top.
    for(SQInteger i = window.live; i <= p->_stacksize; ++i)
        if(sq_type(stack[i]) != OT_NULL) return SQ_JIT_NATIVE_GUARD_FAILED;

    if(nullable) {
        // In the ternary, GET swaps the membership boolean out of r2.
        // On a miss EXISTS leaves temp_reg alone and r3 is set to null.
        if(value) {
            *out = *value;
            vm->temp_reg = true;
            if(window.live > 3) stack[3] = cache;
        } else {
            out->Null();
            if(window.live > 3) stack[3].Null();
        }
        if(window.live > 2) stack[2] = *out;
        return SQ_JIT_NATIVE_RETURNED;
    }
    // GET swaps the table into temp_reg. Keep the return operand only if
    // it belongs to the live frame. Array cloning has no user hooks.
    if(copy) *out = _array(*value)->Clone();
    else *out = *value;
    vm->temp_reg = cache;
    if(window.live > 2) stack[2] = *out;
    if(initialize && window.live > 3) stack[3].Null();
    return SQ_JIT_NATIVE_RETURNED;
}

static bool lookup_prefix(const SQInstruction *c, SQInteger outer)
{
    return c[0].op == _OP_GETOUTER && c[0]._arg0 == 2 && c[0]._arg1 == outer &&
        c[1].op == _OP_EXISTS && c[1]._arg0 == 2 && c[1]._arg1 == 2 && c[1]._arg2 == 1 &&
        c[2].op == _OP_JZ && c[2]._arg0 == 2 &&
        c[3].op == _OP_GETOUTER && c[3]._arg1 == outer &&
        c[4].op == _OP_GET && c[4]._arg0 == 2 && c[4]._arg1 == c[3]._arg0 && c[4]._arg2 == 1;
}

// Only this complete body can be treated as a side-effect-free lookup.
// Both branch targets matter. A different default may invoke user code.
static bool optional_lookup(SQFunctionProto *p)
{
    if(!p || p->_nparameters != 2 || p->_ndefaultparams || p->_varparams || p->_bgenerator ||
       p->_ninstructions != 9 || p->_stacksize != 4 || p->_noutervalues != 1) return false;
    const auto *c = p->_instructions;
    return lookup_prefix(c, 0) &&
        c[2]._arg1 == 3 && c[3]._arg0 == 3 && c[5].op == _OP_JMP && c[5]._arg1 == 2 &&
        c[6].op == _OP_LOADNULLS && c[6]._arg0 == 3 && c[6]._arg1 == 1 &&
        c[7].op == _OP_MOVE && c[7]._arg0 == 2 && c[7]._arg1 == 3 &&
        c[8].op == _OP_RETURN && c[8]._arg0 == 1 && c[8]._arg1 == 2;
}

// Resolve on each entry. The closure, its captured table and the table's
// contents can all change independently between calls.
SQTable *sqjit_optional_lookup_table(SQClosure *fn)
{
    if(!fn || fn->_env || !optional_lookup(fn->_function)) return nullptr;
    const auto &cell = fn->_outervalues[0];
    if(sq_type(cell) != OT_OUTER || !_outer(cell)->_valptr) return nullptr;
    const auto &value = *_outer(cell)->_valptr;
    return sq_type(value) == OT_TABLE ? _table(value) : nullptr;
}

static bool compile_lookup_hit(SQFunctionProto *p, SQJitNative *native)
{
    if(!p || p->_nparameters != 2 || p->_varparams || p->_bgenerator ||
       p->_ninstructions < 7 || p->_stacksize < 3 || p->_stacksize > MAX_FUNC_STACKSIZE) return false;
    const auto *c = p->_instructions;
    const SQInteger outer = c[0]._arg1;
    if(c[0].op != _OP_GETOUTER || c[0]._arg0 != 2 || outer < 0 || outer >= p->_noutervalues)
        return false;
    const bool initialize = c[1].op == _OP_LOADNULLS;
    if(initialize) {
        // If the live outer is a table, the EQ with null is false. The
        // entire initializer is on the unexecuted arm of this branch.
        if(p->_stacksize < 4 || c[1]._arg0 != 3 || c[1]._arg1 != 1 ||
           c[2].op != _OP_EQ || c[2]._arg0 != 2 || c[2]._arg1 != 3 ||
           c[2]._arg2 != 2 || c[2]._arg3 || c[3].op != _OP_JZ ||
           c[3]._arg0 != 2 || c[3]._arg1 < 0 || c[3]._arg1 > p->_ninstructions - 11)
            return false;
        c += 4 + c[3]._arg1;
    }
    if(!lookup_prefix(c, outer)) return false;
    if(!initialize && optional_lookup(p)) {
        native->_code.SetStub((void *)lookup_hit<false,false,true>);
        native->_native_kind = SQ_JIT_NATIVE_TABLE_LOOKUP;
        native->_stack_storage_slots = p->_stacksize;
        native->_stack_live_slots = 2;
        return true;
    }
    if(c[3]._arg0 != 2) return false;
    const bool copy = c[5].op == _OP_CLONE;
    if(copy && (c[5]._arg0 != 2 || c[5]._arg1 != 2)) return false;
    const auto &ret = c[copy ? 6 : 5];
    if(ret.op != _OP_RETURN || ret._arg0 != 1 || ret._arg1 != 2 ||
       c[2]._arg1 != (copy ? 4 : 3) || &ret + 1 >= p->_instructions + p->_ninstructions)
        return false;

    SQJitNativeObjectFn entry = initialize ?
        (copy ? lookup_hit<true,true> : lookup_hit<true,false>) :
        (copy ? lookup_hit<false,true> : lookup_hit<false,false>);
    native->_code.SetStub((void *)entry);
    native->_native_kind = SQ_JIT_NATIVE_TABLE_LOOKUP;
    native->_stack_storage_slots = p->_stacksize;
    native->_stack_live_slots = 2;
    return true;
}

// Two plain instance fields can be checked without logging speculative
// writes. Re-read both slots on every call, even for a warmed-up method.
template<bool checkEqual>
static SQInteger integer_field_pair(SQObjectPtr *stack, SQObjectPtr *out, SQClosure *cl)
{
    if(!stack || !out || !cl || cl->_env || sq_type(stack[0]) != OT_INSTANCE)
        return SQ_JIT_NATIVE_GUARD_FAILED;
    auto *p = cl->_function;
    auto &ctx = sqjit_context(p->_sharedstate);
    auto *vm = ctx.active_vm;
    SQJitCallWindow window{};
    if(!vm || ctx.active_logs || !SQJitCallWindow::Locate(vm, stack, window) ||
       window.live < p->_nparameters || window.capacity < p->_stacksize + MIN_STACK_OVERHEAD ||
       (vm->_openouters && vm->_openouters->_valptr >= stack))
        return SQ_JIT_NATIVE_GUARD_FAILED;
    const auto *c = p->_instructions;
    auto *a = sq_member_raw_slot(stack[0], p->_literals[c[0]._arg1]);
    auto *b = sq_member_raw_slot(stack[0], p->_literals[c[1]._arg1]);
    if(!a || !b || sq_type(*a) != OT_INTEGER || sq_type(*b) != OT_INTEGER)
        return SQ_JIT_NATIVE_GUARD_FAILED;
    const SQInteger left = _integer(*a), right = _integer(*b);
    // Let the VM execute the original throw, including any caller's trap.
    if(checkEqual && left != right) return SQ_JIT_NATIVE_GUARD_FAILED;

    // GETK twice drops the old temporary and slot 1, keeping the previous
    // owner of slot 2 in temp_reg. Never release a final owner speculatively.
    if(!SQJitWriteLog::CanDiscardScratch(ctx, stack + 1, 1))
        return SQ_JIT_NATIVE_GUARD_FAILED;
    _Swap(ctx.active_vm->temp_reg, stack[2]);
    stack[1].Null();
    stack[2].Null();
    if(checkEqual) out->Null();
    else *out = SQInteger(SQUnsignedInteger(left) - SQUnsignedInteger(right));
    return SQ_JIT_NATIVE_RETURNED;
}

static bool compile_integer_field_pair(SQFunctionProto *p, SQObjectPtr *entry, SQJitNative *native)
{
    if(!p || !native || !entry || p->_nparameters != 1 || p->_stacksize != 3 ||
       p->_varparams || p->_bgenerator || (p->_ninstructions != 4 && p->_ninstructions != 7) ||
       sq_type(entry[0]) != OT_INSTANCE) return false;
    auto literal = [p](SQInteger i) {
        return i >= 0 && i < p->_nliterals && sq_type(p->_literals[i]) == OT_STRING;
    };
    const auto *c = p->_instructions;
    for(int i = 0; i < 2; ++i) {
        if(c[i].op != _OP_GETK || c[i]._arg0 != i+1 || c[i]._arg2 != 0 || !literal(c[i]._arg1))
            return false;
        auto *slot = sq_member_raw_slot(entry[0], p->_literals[c[i]._arg1]);
        if(!slot || sq_type(*slot) != OT_INTEGER) return false;
    }
    if(c[2]._arg0 != 1 || c[2]._arg1 != 2 || c[2]._arg2 != 1 || c[2]._arg3) return false;
    if(p->_ninstructions == 4) {
        // return a - b
        if(c[2].op != _OP_SUB || c[3].op != _OP_RETURN || c[3]._arg0 != 1 || c[3]._arg1 != 1)
            return false;
        native->_code.SetStub((void *)integer_field_pair<false>);
    } else {
        // if (a != b) throw literal
        if(c[2].op != _OP_NE || c[3].op != _OP_JZ || c[3]._arg0 != 1 || c[3]._arg1 != 2 ||
           c[4].op != _OP_LOAD || c[4]._arg0 != 1 || !literal(c[4]._arg1) ||
           c[5].op != _OP_THROW || c[5]._arg0 != 1 ||
           c[6].op != _OP_RETURN || c[6]._arg0 != 0xff) return false;
        native->_code.SetStub((void *)integer_field_pair<true>);
    }
    native->_native_kind = SQ_JIT_NATIVE_FIELD_PAIR;
    native->_stack_storage_slots = p->_stacksize;
    native->_stack_live_slots = 0;
    return true;
}

bool sqjit_compile_specialized_proto(SQFunctionProto *proto, SQObjectPtr *entry_stack,
    SQJitNative *native)
{
    if(compile_integer_field_pair(proto, entry_stack, native) ||
       sqjit_compile_byte_cursor(proto, native) || sqjit_compile_string_method(proto, native) ||
       compile_append_literal(proto, native) || compile_lookup_hit(proto, native)) return true;
    bool compiled = sqjit_compile_byte_load(proto, native) ||
        sqjit_compile_byte_scan(proto, native) ||
        sqjit_compile_numeric_select_proto(proto, native) ||
        sqjit_compile_accessor_proto(proto, entry_stack, native) ||
        sqjit_compile_guarded_accessor_proto(proto, native) ||
        sqjit_compile_checked_accessor_proto(proto, native) ||
        sqjit_compile_checked_setter_proto(proto, native) ||
        sqjit_compile_setter_proto(proto, native) ||
        sqjit_compile_guarded_setter_proto(proto, native);
    if(compiled && entry_stack && native->_native_kind == SQ_JIT_NATIVE_SETTER) {
        for(SQInteger n = 0; n < native->_setter_count; ++n) {
            SQInteger literal = native->_setter_field_literal_indices[n];
            // The C++ stub only writes existing receiver fields. A missing
            // implicit-receiver field may need VM-root fallback; leave that
            // case to the backend's transactional, VM-aware store mechanism.
            if(native->_setter_base_slots[n] == 0 &&
                native->_setter_array_indices[n] < 0 && native->_setter_index_slots[n] < 0 &&
                literal >= 0 && literal < proto->_nliterals &&
                !sq_member_raw_slot(entry_stack[0], proto->_literals[literal])) {
                native->~SQJitNative();
                new (native) SQJitNative();
                native->_ninstructions = proto->_ninstructions;
                return false;
            }
        }
    }
    // These stubs read arguments and write only the separate result or heap.
    if(compiled) {
        native->_stack_live_slots = 0;
        native->_stack_storage_slots = proto->_nparameters;
    }
    return compiled;
}
