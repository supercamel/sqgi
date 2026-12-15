// Operations that can keep the instruction pointer in a local register.
// A miss must leave the entire instruction untouched. In particular no
// assignment here may cause a final release, which can reenter the VM.
#ifndef SQVM_FAST_H
#define SQVM_FAST_H

namespace SQFast {
inline bool canDrop(const SQObject &o)
{
    return !ISREFCOUNTED(sq_type(o)) || _refcounted(o)->_uiRef > 1;
}

inline bool canDropBoth(const SQObject &a, const SQObject &b)
{
    // PREPCALLK may replace the last two references to the old receiver.
    if(ISREFCOUNTED(sq_type(a)) && ISREFCOUNTED(sq_type(b)) && _refcounted(a) == _refcounted(b))
        return _refcounted(a)->_uiRef > 2;
    return canDrop(a) && canDrop(b);
}

inline void replace(SQObjectPtr &dst, const SQObject &value)
{
    assert(canDrop(dst));
    if(ISREFCOUNTED(sq_type(dst))) --_refcounted(dst)->_uiRef;
    dst._unVal = value._unVal;
    dst._type = value._type;
    __AddRef(dst._type, dst._unVal);
}

inline bool copy(SQObjectPtr &dst, const SQObject &value)
{
    if(!canDrop(dst)) return false;
    replace(dst, value);
    return true;
}

inline bool scalar(SQObjectPtr &dst, SQObjectType type, SQInteger n)
{
    SQObject value;
    value._type = type;
    value._unVal.raw = 0;
    value._unVal.nInteger = n;
    return copy(dst, value);
}

inline bool isFalse(const SQObject &obj)
{
    return sq_type(obj) == OT_FLOAT ? _float(obj) == SQFloat(0) : _integer(obj) == 0;
}

inline const SQObjectPtr *cachedMember(SQFunctionProto *p, const SQInstruction *ip,
    const SQObjectPtr &self, const SQObjectPtr &key, bool &method)
{
    const SQUnsignedInteger pc = ip - p->_instructions;
    if(pc >= p->_membercache_offsets.size()) return NULL;
    const SQUnsignedInteger index = p->_membercache_offsets[pc];
    if(index >= p->_membercache.size()) return NULL;
    const auto &cache = p->_membercache[index];
    const SQUnsignedInteger slot = cache._index;
    if(sq_type(self) == OT_INSTANCE) {
        auto *instance = _instance(self);
        auto *klass = instance->_class;
        if(sq_type(cache._owner) != OT_CLASS || klass != _class(cache._owner)) return NULL;
        if(cache._kind == SQ_MEMBER_CACHE_INSTANCE_FIELD && slot < klass->_defaultvalues.size())
            return &instance->_values[slot];
        if(cache._kind == SQ_MEMBER_CACHE_INSTANCE_METHOD && slot < klass->_methods.size()) {
            method = true;
            return &klass->_methods[slot].val;
        }
    } else if(sq_type(self) == OT_TABLE && cache._kind == SQ_MEMBER_CACHE_TABLE_SLOT) {
        const SQObjectPtr *actual, *value;
        if(_table(self)->RawSlotAt(cache._index, &actual, &value) &&
           sq_type(*actual) == sq_type(key) && _rawval(*actual) == _rawval(key)) return value;
    }
    return NULL;
}

// Each call site supplies a constant opcode so the compiler emits only its
// own case. Return to the ordinary handler for dynamic calls and slow paths.
template<SQOpcode op>
#if defined(__GNUC__) || defined(__clang__)
__attribute__((always_inline))
#endif
inline bool step(SQVM *vm, const SQInstruction *ip, SQInstruction *&next, bool jit)
{
    auto *r = vm->Registers();
    auto *cl = _closure(vm->ci->_closure);
    auto *p = cl->_function;
    auto *literals = vm->ci->_literals;
    auto &scratch = vm->temp_reg;
    const auto a = ip->_arg0;
    const auto b = ip->_arg1;
    const auto c = ip->_arg2;
    const auto d = ip->_arg3;
    switch(op) {
    case _OP_MOVE: return copy(r[a], r[b]);
    case _OP_LOAD: return copy(r[a], literals[b]);
    case _OP_GETOUTER: return copy(r[a], *_outer(cl->_outervalues[b])->_valptr);
    case _OP_LOADINT: return scalar(r[a], OT_INTEGER, b);
    case _OP_LOADBOOL: return scalar(r[a], OT_BOOL, b != 0);
    case _OP_LOADNULLS: return b == 1 && scalar(r[a], OT_NULL, 0);
    case _OP_DMOVE: case _OP_DLOAD:
        if(a == c || !canDropBoth(r[a], r[c])) return false;
        replace(r[a], op == _OP_DMOVE ? r[b] : literals[b]);
        replace(r[c], op == _OP_DMOVE ? r[d] : literals[d]);
        return true;
    case _OP_ADD: case _OP_SUB: {
        if(sq_type(r[c]) != OT_INTEGER || sq_type(r[b]) != OT_INTEGER) return false;
        const auto x = (SQUnsignedInteger)_integer(r[c]), y = (SQUnsignedInteger)_integer(r[b]);
        return scalar(r[a], OT_INTEGER, (SQInteger)(op == _OP_ADD ? x + y : x - y));
    }
    case _OP_EQ: case _OP_NE: {
        const auto &x = r[c], &y = d ? literals[b] : r[b];
        bool equal;
        if(!SQVM::IsEqual(x, y, equal)) return false;
        return scalar(r[a], OT_BOOL, equal != (op == _OP_NE));
    }
    case _OP_NOT: return scalar(r[a], OT_BOOL, isFalse(r[b]));
    case _OP_OR: case _OP_AND:
        if(isFalse(r[c]) == (op == _OP_AND)) {
            if(a != c && !copy(r[a], r[c])) return false;
            next += b;
        }
        return true;
    case _OP_JZ:
#ifdef SQ_ENABLE_JIT
        if(jit && (!p->_jit || p->_jit->MayEnterLoop(ip - p->_instructions))) return false;
#endif
        if(isFalse(r[a])) next += b;
        return true;
    case _OP_JMP:
        if(jit && b < 0) return false;
        next += b;
        return true;
    case _OP_JCMP: case _OP_CMP: {
#ifdef SQ_ENABLE_JIT
        if(op == _OP_JCMP && jit && (!p->_jit || p->_jit->MayEnterLoop(ip - p->_instructions))) return false;
#endif
        const auto &x = r[c], &y = r[op == _OP_JCMP ? a : b];
        if(sq_type(x) != OT_INTEGER || sq_type(y) != OT_INTEGER) return false;
        bool result;
        switch(d) {
        case CMP_L:  result = _integer(x) <  _integer(y); break;
        case CMP_LE: result = _integer(x) <= _integer(y); break;
        case CMP_G:  result = _integer(x) >  _integer(y); break;
        case CMP_GE: result = _integer(x) >= _integer(y); break;
        default: return false;
        }
        if(op == _OP_CMP) return scalar(r[a], OT_BOOL, result);
        // JCMP discards an owning scratch value before branching. A release
        // hook must see the next sequential PC, even when the branch is taken.
        if(ISREFCOUNTED(sq_type(scratch)) && !scalar(scratch, OT_BOOL, result)) return false;
        if(!result) next += b;
        return true;
    }
    case _OP_GET: {
        const auto &self = r[b], &key = r[c];
        const SQObjectPtr *slot = NULL;
        if(sq_type(self) == OT_ARRAY && sq_type(key) == OT_INTEGER &&
           (SQUnsignedInteger)_integer(key) < (SQUnsignedInteger)_array(self)->Size()) {
            slot = &_array(self)->_values[_integer(key)];
            if(!ISREFCOUNTED(sq_type(*slot)) && !ISREFCOUNTED(sq_type(r[a])) &&
               !ISREFCOUNTED(sq_type(scratch))) return copy(r[a], *slot);
        } else if(sq_type(self) == OT_TABLE) slot = _table(self)->GetRawSlot(key);
        if(!slot || !copy(scratch, _realval(*slot))) return false;
        _Swap(r[a], scratch);
        return true;
    }
    case _OP_EXISTS: {
        if(sq_type(r[b]) != OT_TABLE || !canDropBoth(scratch, r[a])) return false;
        auto *slot = _table(r[b])->GetRawSlot(r[c]);
        if(slot) replace(scratch, _realval(*slot));
        return scalar(r[a], OT_BOOL, slot != NULL);
    }
    case _OP_PREPCALLK: case _OP_GETK: {
        if(op == _OP_PREPCALLK && ip->op != _OP_PREPCALLK) return false;
        const auto &self = r[c], &key = literals[b];
        if(op == _OP_PREPCALLK && sq_type(self) == OT_ARRAY && sq_type(key) == OT_STRING) {
            // The ordinary array handler writes both registers directly
            // and leaves temp_reg untouched. Use its live delegate targets.
            auto *ss = vm->_sharedstate;
            if(a == d || !canDropBoth(r[a], r[d])) return false;
            const auto *name = _string(key);
            const auto *fn = name == _string(ss->_array_len_key) ? &ss->_array_len_closure :
                name == _string(ss->_array_append_key) ? &ss->_array_append_closure :
                name == _string(ss->_array_push_key) ? &ss->_array_push_closure : NULL;
            if(!fn) return false;
            replace(r[d], self);
            replace(r[a], *fn);
            return true;
        }
        if(op == _OP_PREPCALLK && !canDropBoth(scratch, r[d])) return false;
        bool method = false;
        const SQObjectPtr *slot;
        if(op == _OP_PREPCALLK && sq_type(self) == OT_STRING && sq_type(key) == OT_STRING)
            slot = _table(vm->_sharedstate->_string_default_delegate)->GetRawSlot(key);
        else slot = cachedMember(p, ip, self, key, method);
        if(!slot) return false;
        const SQObject &value = method ? static_cast<const SQObject&>(*slot) : _realval(*slot);
        if(op == _OP_PREPCALLK) replace(scratch, value);
        else if(!copy(scratch, value)) return false;
        if(op == _OP_PREPCALLK) replace(r[d], self);
        _Swap(r[a], scratch);
        return true;
    }
    case _OP_CALL:
        if(d != 1 || sq_type(r[b]) != OT_NATIVECLOSURE ||
           (sq_type(r[c]) != OT_STRING && sq_type(r[c]) != OT_ARRAY) ||
           !_nativeclosure(r[b])->IsLengthFor(sq_type(r[c]))) return false;
        return a == 0xff || scalar(r[a], OT_INTEGER,
            sq_type(r[c]) == OT_STRING ? _string(r[c])->_len : _array(r[c])->Size());
    default: return false;
    }
}
}
#endif
