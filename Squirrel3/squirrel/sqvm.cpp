/*
    see copyright notice in squirrel.h
*/
#include "sqpcheader.h"
#include <math.h>
#include <stdlib.h>
#include "sqopcodes.h"
#include "sqdispatch.h"
#include "sqvm.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqstring.h"
#include "sqstringsplit.h"
#include "sqtable.h"
#include "squserdata.h"
#include "sqarray.h"
#include "sqclass.h"
#include "sqmembercache.h"
#include "sqnativebuiltins.h"
#include "sqmemberslot.h"
#ifdef SQ_ENABLE_JIT
#include "jit/sqjit.h"
#include "jit/sqjit_context.h"
#include "jit/sqjit_diagnostics.h"
#include "jit/sqjit_feedback.h"
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
#include "jit/sqjit_dispatch.h"
// The handwritten compiler specializes from the live frame at compilation.
#define SQ_JIT_FB_CUR() static_cast<SQJitFeedback *>(nullptr)
#else
#define SQ_JIT_FB_CUR() ((jit_enabled && ci && sq_type(ci->_closure) == OT_CLOSURE && _closure(ci->_closure)->_function->_jit && _closure(ci->_closure)->_function->_jit->_feedback && _closure(ci->_closure)->_function->_jit->_feedback->active) ? _closure(ci->_closure)->_function->_jit->_feedback : (SQJitFeedback *)NULL)
#endif
#define SQ_JIT_FB_IP() ((SQInteger)((ci->_ip - 1) - _closure(ci->_closure)->_function->_instructions))
#define SQ_JIT_FB_ARITH(a, b) do { if(SQJitFeedback *fb = SQ_JIT_FB_CUR()) sqjit_feedback_record_arith(fb, SQ_JIT_FB_IP(), (a), (b)); } while(0)
#else
#define SQ_JIT_FB_ARITH(a, b) ((void)0)
#endif
#include <iostream>
#include <limits>
#include "sqvm_fast.h"

#define TOP() (_stack._vals[_top-1])
#define TARGET STK(arg0)
#define STK(a) Registers()[(a)]

// Fuse a prepared numeric conversion with its immediately following CALL.
// PREPCALLK has already resolved the live delegate and populated both slots.
static void sq_vm_try_number_call(SQVM *vm, const SQInstruction &prep)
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
       !sq_isnumeric(stack[base]) || sq_type(target) != OT_NATIVECLOSURE) return;

    // A normal call leaves its pushed result in the caller's register if
    // that register is live. Let CallNative handle observable releases.
    if(base >= vm->_top || ISREFCOUNTED(sq_type(stack[base + 1])) ||
       (base + 2 >= vm->_top && sq_type(stack[base + 2]) != OT_NULL)) return;

    const auto callee = _nativeclosure(target);
    SQObjectPtr value;
    if(sq_type(stack[base]) == OT_INTEGER &&
       sq_native_number_matches(callee, sq_native_number_tochar())) {
        const SQChar ch = (SQChar)_integer(stack[base]);
        value = SQString::Create(vm->_sharedstate, &ch, 1);
    } else if(sq_native_number_matches(callee, sq_native_number_tofloat())) {
        value = tofloat(stack[base]);
    } else return;

    ++frame->_ip;
    if(base + 1 < vm->_top) stack[base + 1] = value;
    else stack[base + 1].Null();
    if(call->_arg0 != 0xFF) stack[vm->_stackbase + call->_arg0] = value;
}

// PREPCALLK has already written the live method and receiver. Consume only
// a matching adjacent zero-argument CALL, preserving both scratch slots
// and the normal instruction pointer when the method was replaced.
static inline void sq_vm_try_length(SQVM *vm, const SQInstruction &prep)
{
    const SQInstruction *call = vm->ci->_ip;
    auto *p = _closure(vm->ci->_closure)->_function;
    if(call >= p->_instructions + p->_ninstructions || call->op != _OP_CALL ||
       call->_arg1 != prep._arg0 || call->_arg2 != prep._arg3 ||
       call->_arg3 != 1 || vm->_debughook) return;

    auto *stack = vm->Registers();
    const SQObjectPtr &method = stack[prep._arg0], &self = stack[prep._arg3];
    if(sq_type(method) != OT_NATIVECLOSURE ||
       !_nativeclosure(method)->IsLengthFor(sq_type(self))) return;

    SQInteger length;
    if(sq_type(self) == OT_STRING) length = _string(self)->_len;
    else if(sq_type(self) == OT_ARRAY) length = _array(self)->Size();
    else return;
    ++vm->ci->_ip;
    if(call->_arg0 != 0xFF) stack[call->_arg0] = length;
}

static inline bool sq_vm_integer_bitwise(SQUnsignedInteger op, SQInteger left, SQInteger right, SQObjectPtr &out)
{
    const SQUnsignedInteger shift = (SQUnsignedInteger)right & (std::numeric_limits<SQUnsignedInteger>::digits - 1);
    SQInteger result;
    switch(op) {
        case BW_AND: result = left & right; break;
        case BW_OR: result = left | right; break;
        case BW_XOR: result = left ^ right; break;
        case BW_SHIFTL: result = (SQInteger)((SQUnsignedInteger)left << shift); break;
        case BW_SHIFTR: result = left >> shift; break;
        case BW_USHIFTR: result = (SQInteger)((SQUnsignedInteger)left >> shift); break;
        default: return false;
    }
    out = result;
    return true;
}

bool SQVM::BW_OP(SQUnsignedInteger op, SQObjectPtr &trg, const SQObjectPtr &o1, const SQObjectPtr &o2)
{
    if((sq_type(o1) | sq_type(o2)) == OT_INTEGER) {
        if(sq_vm_integer_bitwise(op, _integer(o1), _integer(o2), trg)) return true;
        Raise_Error(_SC("internal vm error bitwise op failed"));
    } else {
        Raise_Error(_SC("bitwise op between '%s' and '%s'"), GetTypeName(o1), GetTypeName(o2));
    }
    return false;
}

#define _ARITH_(op,trg,o1,o2) \
{ \
    SQInteger tmask = sq_type(o1)|sq_type(o2); \
    switch(tmask) { \
        case OT_INTEGER: trg = (SQInteger)((SQUnsignedInteger)_integer(o1) op (SQUnsignedInteger)_integer(o2));break; \
        case (OT_FLOAT|OT_INTEGER): \
        case (OT_FLOAT): trg = tofloat(o1) op tofloat(o2); break;\
        default: _GUARD(ARITH_OP((#op)[0],trg,o1,o2)); break;\
    } \
}

#define _ARITH_NOZERO(op,trg,o1,o2,err) \
{ \
    SQInteger tmask = sq_type(o1)|sq_type(o2); \
    switch(tmask) { \
        case OT_INTEGER: { SQInteger i2 = _integer(o2); if(i2 == 0) { Raise_Error(err); SQ_THROW(); } if(i2 == -1 && _integer(o1) == std::numeric_limits<SQInteger>::min()) { Raise_Error(_SC("integer overflow")); SQ_THROW(); } trg = _integer(o1) op i2; } break;\
        case (OT_FLOAT|OT_INTEGER): \
        case (OT_FLOAT): trg = tofloat(o1) op tofloat(o2); break;\
        default: _GUARD(ARITH_OP((#op)[0],trg,o1,o2)); break;\
    } \
}

bool SQVM::ARITH_OP(SQUnsignedInteger op,SQObjectPtr &trg,const SQObjectPtr &o1,const SQObjectPtr &o2)
{
    SQInteger tmask = sq_type(o1)| sq_type(o2);
    switch(tmask) {
        case OT_INTEGER:{
            SQInteger res, i1 = _integer(o1), i2 = _integer(o2);
            switch(op) {
            case '+': res = (SQInteger)((SQUnsignedInteger)i1 + (SQUnsignedInteger)i2); break;
            case '-': res = (SQInteger)((SQUnsignedInteger)i1 - (SQUnsignedInteger)i2); break;
            case '/': if (i2 == 0) { Raise_Error(_SC("division by zero")); return false; }
                    else if (i2 == -1 && i1 == std::numeric_limits<SQInteger>::min()) { Raise_Error(_SC("integer overflow")); return false; }
                    res = i1 / i2;
                    break;
            case '*': res = (SQInteger)((SQUnsignedInteger)i1 * (SQUnsignedInteger)i2); break;
            case '%': if (i2 == 0) { Raise_Error(_SC("modulo by zero")); return false; }
                    else if (i2 == -1) { res = 0; break; }
                    res = i1 % i2;
                    break;
            default: res = 0xDEADBEEF;
            }
            trg = res; }
            break;
        case (OT_FLOAT|OT_INTEGER):
        case (OT_FLOAT):{
            SQFloat res, f1 = tofloat(o1), f2 = tofloat(o2);
            switch(op) {
            case '+': res = f1 + f2; break;
            case '-': res = f1 - f2; break;
            case '/': res = f1 / f2; break;
            case '*': res = f1 * f2; break;
            case '%': res = SQFloat(fmod((double)f1,(double)f2)); break;
            default: res = 0x0f;
            }
            trg = res; }
            break;
        default:
            if(op == '+' && (tmask & _RT_STRING)){
                if(&trg == &o1 && sq_type(o1) == OT_STRING && StringAppendInPlace(trg, o2)) {
                    return true;
                }
                if(!StringCat(o1, o2, trg)) return false;
            }
            else if(!ArithMetaMethod(op,o1,o2,trg)) {
                return false;
            }
    }
    return true;
}

SQVM::SQVM(SQSharedState *ss) : _callstackdata(SQRuntimeStorage(ss))
{
    _sharedstate=ss;
    _suspended = SQFalse;
    _suspended_target = -1;
    _suspended_root = SQFalse;
    _suspended_traps = -1;
    _foreignptr = NULL;
    _nnativecalls = 0;
    _nmetamethodscall = 0;
    _lasterror.Null();
    _errorhandler.Null();
    _debughook = false;
    _debughook_native = NULL;
    _debughook_closure.Null();
    _openouters = NULL;
    ci = NULL;
    _releasehook = NULL;
    INIT_CHAIN();ADD_TO_CHAIN(&_ss(this)->_gc_chain,this);
}

void SQVM::Finalize()
{
    if(_releasehook) { _releasehook(_foreignptr,0); _releasehook = NULL; }
    if(_openouters) CloseOuters(&_stack._vals[0]);
    _roottable.Null();
    _lasterror.Null();
    _errorhandler.Null();
    _debughook = false;
    _debughook_native = NULL;
    _debughook_closure.Null();
    temp_reg.Null();
    _callstackdata.resize(0);
    // PopGet and tail calls can leave values above _top. Check every
    // slot, skipping runs of nulls in the unused part of a child stack.
    const SQUnsignedInteger count = _stack.size();
    SQUnsignedInteger i = 0;
    while(i + 8 <= count) {
        const SQObjectPtr *slot = _stack._vals + i;
        // Every non-null type has a distinct bit outside OT_NULL.
        if((sq_type(slot[0]) | sq_type(slot[1]) | sq_type(slot[2]) | sq_type(slot[3]) |
            sq_type(slot[4]) | sq_type(slot[5]) | sq_type(slot[6]) | sq_type(slot[7])) == OT_NULL) {
            i += 8;
        } else {
            for(unsigned j = 0; j < 8; ++j, ++i)
                if(sq_type(_stack[i]) != OT_NULL) _stack[i].Null();
        }
    }
    for(; i < count; ++i)
        if(sq_type(_stack[i]) != OT_NULL) _stack[i].Null();
}

SQVM::~SQVM()
{
    Finalize();
    SQSharedState *ss = _ss(this);
    if(_stack.size() == SQSharedState::ChildStackSlots &&
       _stack.capacity() == SQSharedState::ChildStackSlots &&
       ss->_spare_count < SQSharedState::MaxSpareStacks)
        _stack.swap(ss->_spare_stacks[ss->_spare_count++]);
    REMOVE_FROM_CHAIN(&_ss(this)->_gc_chain,this);
}

bool SQVM::ArithMetaMethod(SQInteger op,const SQObjectPtr &o1,const SQObjectPtr &o2,SQObjectPtr &dest)
{
    SQMetaMethod mm;
    switch(op){
        case _SC('+'): mm=MT_ADD; break;
        case _SC('-'): mm=MT_SUB; break;
        case _SC('/'): mm=MT_DIV; break;
        case _SC('*'): mm=MT_MUL; break;
        case _SC('%'): mm=MT_MODULO; break;
        default: mm = MT_ADD; assert(0); break; //shutup compiler
    }
    if(is_delegable(o1) && _delegable(o1)->_delegate) {

        SQObjectPtr closure;
        if(_delegable(o1)->GetMetaMethod(this, mm, closure)) {
            Push(o1);Push(o2);
            return CallMetaMethod(closure,mm,2,dest);
        }
    }
    Raise_Error(_SC("arith op %c on between '%s' and '%s'"),(int)op,GetTypeName(o1),GetTypeName(o2));
    return false;
}

bool SQVM::NEG_OP(SQObjectPtr &trg,const SQObjectPtr &o)
{

    switch(sq_type(o)) {
    case OT_INTEGER:
        trg = (SQInteger)((SQUnsignedInteger)0 - (SQUnsignedInteger)_integer(o));
        return true;
    case OT_FLOAT:
        trg = -_float(o);
        return true;
    case OT_TABLE:
    case OT_USERDATA:
    case OT_INSTANCE:
        if(_delegable(o)->_delegate) {
            SQObjectPtr closure;
            if(_delegable(o)->GetMetaMethod(this, MT_UNM, closure)) {
                Push(o);
                if(!CallMetaMethod(closure, MT_UNM, 1, temp_reg)) return false;
                _Swap(trg,temp_reg);
                return true;

            }
        }
    default:break; //shutup compiler
    }
    Raise_Error(_SC("attempt to negate a %s"), GetTypeName(o));
    return false;
}

#define _RET_SUCCEED(exp) { result = (exp); return true; }
static SQInteger sq_string_compare(const SQString *a, const SQString *b)
{
    SQInteger minlen = a->_len < b->_len ? a->_len : b->_len;
    for(SQInteger i = 0; i < minlen; i++) {
        if(a->_val[i] != b->_val[i]) {
            return a->_val[i] < b->_val[i] ? -1 : 1;
        }
    }
    if(a->_len == b->_len) {
        return 0;
    }
    return a->_len < b->_len ? -1 : 1;
}

bool SQVM::ObjCmp(const SQObjectPtr &o1,const SQObjectPtr &o2,SQInteger &result)
{
    SQObjectType t1 = sq_type(o1), t2 = sq_type(o2);
    if(t1 == t2) {
        if(_rawval(o1) == _rawval(o2))_RET_SUCCEED(0);
        SQObjectPtr res;
        switch(t1){
        case OT_STRING:
            _RET_SUCCEED(sq_string_compare(_string(o1), _string(o2)));
        case OT_INTEGER:
            _RET_SUCCEED((_integer(o1)<_integer(o2))?-1:1);
        case OT_FLOAT:
            _RET_SUCCEED((_float(o1)<_float(o2))?-1:1);
        case OT_TABLE:
        case OT_USERDATA:
        case OT_INSTANCE:
            if(_delegable(o1)->_delegate) {
                SQObjectPtr closure;
                if(_delegable(o1)->GetMetaMethod(this, MT_CMP, closure)) {
                    Push(o1);Push(o2);
                    if(CallMetaMethod(closure,MT_CMP,2,res)) {
                        if(sq_type(res) != OT_INTEGER) {
                            Raise_Error(_SC("_cmp must return an integer"));
                            return false;
                        }
                        _RET_SUCCEED(_integer(res))
                    }
                    return false;
                }
            }
            //continues through (no break needed)
        default:
            _RET_SUCCEED( _userpointer(o1) < _userpointer(o2)?-1:1 );
        }
        assert(0);
        //if(type(res)!=OT_INTEGER) { Raise_CompareError(o1,o2); return false; }
        //  _RET_SUCCEED(_integer(res));

    }
    else{
        if(sq_isnumeric(o1) && sq_isnumeric(o2)){
            if((t1==OT_INTEGER) && (t2==OT_FLOAT)) {
                if( _integer(o1)==_float(o2) ) { _RET_SUCCEED(0); }
                else if( _integer(o1)<_float(o2) ) { _RET_SUCCEED(-1); }
                _RET_SUCCEED(1);
            }
            else{
                if( _float(o1)==_integer(o2) ) { _RET_SUCCEED(0); }
                else if( _float(o1)<_integer(o2) ) { _RET_SUCCEED(-1); }
                _RET_SUCCEED(1);
            }
        }
        else if(t1==OT_NULL) {_RET_SUCCEED(-1);}
        else if(t2==OT_NULL) {_RET_SUCCEED(1);}
        else { Raise_CompareError(o1,o2); return false; }

    }
    assert(0);
    _RET_SUCCEED(0); //cannot happen
}

bool SQVM::CMP_OP(CmpOP op, const SQObjectPtr &o1,const SQObjectPtr &o2,SQObjectPtr &res)
{
    SQInteger r;
    // Integer comparisons need neither object identity nor metamethod lookup.
    // Do not subtract: opposite signed extremes must compare without overflow.
    if((sq_type(o1) | sq_type(o2)) == OT_INTEGER) {
        const SQInteger a = _integer(o1), b = _integer(o2);
        r = (a > b) - (a < b);
    }
    else if(!ObjCmp(o1,o2,r)) {
        return false;
    }
    switch(op) {
        case CMP_G: res = (r > 0); return true;
        case CMP_GE: res = (r >= 0); return true;
        case CMP_L: res = (r < 0); return true;
        case CMP_LE: res = (r <= 0); return true;
        case CMP_3W: res = r; return true;
    }
    assert(0);
    return false;
}

// Decimal integer conversion needs neither printf's format parser nor locale
// machinery. Unsigned subtraction also handles the most negative SQInteger.
static const SQChar *IntegerString(SQInteger value, SQChar *end, SQInteger &length)
{
    SQChar *cursor = end;
    *cursor = 0;
    SQUnsignedInteger magnitude = value < 0 ?
        SQUnsignedInteger(0) - (SQUnsignedInteger)value : (SQUnsignedInteger)value;
    do {
        *--cursor = (SQChar)(_SC('0') + magnitude % 10);
        magnitude /= 10;
    } while(magnitude);
    if(value < 0) *--cursor = _SC('-');
    length = (SQInteger)(end - cursor);
    return cursor;
}

bool SQVM::ToString(const SQObjectPtr &o,SQObjectPtr &res)
{
    switch(sq_type(o)) {
    case OT_STRING:
        res = o;
        return true;
    case OT_FLOAT:
        scsprintf(_sp(sq_rsl(NUMBER_MAX_CHAR+1)),sq_rsl(NUMBER_MAX_CHAR),_SC("%g"),_float(o));
        break;
    case OT_INTEGER: {
        SQInteger val = _integer(o);
        if((SQUnsignedInteger)val < 100) {
            res = _ss(this)->GetSmallIntString(val);
            return true;
        }
        SQChar buffer[NUMBER_MAX_CHAR + 1];
        SQInteger length;
        const SQChar *digits = IntegerString(val, buffer + NUMBER_MAX_CHAR, length);
        SQString *s = SQString::CreateUninterned(_ss(this), length, length);
        memcpy(s->_val, digits, sq_rsl(length));
        res = s;
        return true;
    }
    case OT_BOOL:
        scsprintf(_sp(sq_rsl(6)),sq_rsl(6),_integer(o)?_SC("true"):_SC("false"));
        break;
    case OT_NULL:
        scsprintf(_sp(sq_rsl(5)),sq_rsl(5),_SC("null"));
        break;
    case OT_TABLE:
    case OT_USERDATA:
    case OT_INSTANCE:
        if(_delegable(o)->_delegate) {
            SQObjectPtr closure;
            if(_delegable(o)->GetMetaMethod(this, MT_TOSTRING, closure)) {
                Push(o);
                if(CallMetaMethod(closure,MT_TOSTRING,1,res)) {
                    if(sq_type(res) == OT_STRING)
                        return true;
                }
                else {
                    return false;
                }
            }
        }
    default:
        scsprintf(_sp(sq_rsl((sizeof(void*)*2)+NUMBER_MAX_CHAR)),sq_rsl((sizeof(void*)*2)+NUMBER_MAX_CHAR),_SC("(%s : 0x%p)"),GetTypeName(o),(void*)_rawval(o));
    }
    res = SQString::Create(_ss(this),_spval);
    return true;
}


bool SQVM::StringCat(const SQObjectPtr &str,const SQObjectPtr &obj,SQObjectPtr &dest)
{
    if(sq_type(str) == OT_STRING && sq_type(obj) == OT_STRING) {
        SQInteger l = _string(str)->_len;
        SQInteger ol = _string(obj)->_len;
        if(l == 0) {
            dest = obj;
            return true;
        }
        if(ol == 0) {
            dest = str;
            return true;
        }
        SQInteger newlen = l + ol;
        SQInteger alloclen = (&dest == &str) ? (newlen + (newlen >> 1) + 16) : newlen;
        SQString *res = SQString::CreateUninterned(_ss(this), newlen, alloclen);
        memcpy(res->_val, _stringval(str), sq_rsl(l));
        memcpy(res->_val + l, _stringval(obj), sq_rsl(ol));
        dest = res;
        return true;
    }
    if(sq_type(str) == OT_STRING && sq_type(obj) == OT_INTEGER) {
        SQChar buffer[NUMBER_MAX_CHAR + 1];
        SQInteger ol = 0;
        const SQChar *digits = IntegerString(_integer(obj), buffer + NUMBER_MAX_CHAR, ol);
        SQInteger l = _string(str)->_len;
        SQInteger newlen = l + ol;
        SQInteger alloclen = (&dest == &str) ? (newlen + (newlen >> 1) + 16) : newlen;
        SQString *res = SQString::CreateUninterned(_ss(this), newlen, alloclen);
        if(l > 0) memcpy(res->_val, _stringval(str), sq_rsl(l));
        memcpy(res->_val + l, digits, sq_rsl(ol));
        dest = res;
        return true;
    }
    SQObjectPtr lhs = str, rhs = obj;
    SQObjectPtr a, b;
    if(!ToString(lhs, a)) return false;
    if(!ToString(rhs, b)) return false;
    SQInteger l = _string(a)->_len , ol = _string(b)->_len;
    if(l == 0) { dest = b; return true; }
    if(ol == 0) { dest = a; return true; }
    SQInteger newlen = l + ol;
    SQString *res = SQString::CreateUninterned(_ss(this), newlen, newlen);
    memcpy(res->_val, _stringval(a), sq_rsl(l));
    memcpy(res->_val + l, _stringval(b), sq_rsl(ol));
    dest = res;
    return true;
}

bool SQVM::StringAppendInPlace(SQObjectPtr &str, const SQObjectPtr &obj)
{
    if(sq_type(str) != OT_STRING) {
        return false;
    }

    SQChar numbuf[NUMBER_MAX_CHAR + 1];
    const SQChar *suffix = NULL;
    SQInteger suffixlen = 0;
    SQObjectPtr suffixobj;

    switch(sq_type(obj)) {
        case OT_STRING:
            if(_string(str) == _string(obj)) {
                return false;
            }
            suffix = _stringval(obj);
            suffixlen = _string(obj)->_len;
            break;
        case OT_INTEGER:
            suffix = IntegerString(_integer(obj), numbuf + NUMBER_MAX_CHAR, suffixlen);
            break;
        case OT_FLOAT:
            scsprintf(numbuf, NUMBER_MAX_CHAR + 1, _SC("%g"), _float(obj));
            suffix = numbuf;
            suffixlen = (SQInteger)scstrlen(numbuf);
            break;
        case OT_BOOL:
            suffix = _integer(obj) ? _SC("true") : _SC("false");
            suffixlen = _integer(obj) ? 4 : 5;
            break;
        case OT_NULL:
            suffix = _SC("null");
            suffixlen = 4;
            break;
        default:
            return false;
    }

    SQString *grown = _ss(this)->_stringtable->Append(_string(str), suffix, suffixlen);
    if(!grown) {
        return false;
    }
    str._unVal.pString = grown;
    return true;
}

bool SQVM::TypeOf(const SQObjectPtr &obj1,SQObjectPtr &dest)
{
    if(is_delegable(obj1) && _delegable(obj1)->_delegate) {
        SQObjectPtr closure;
        if(_delegable(obj1)->GetMetaMethod(this, MT_TYPEOF, closure)) {
            Push(obj1);
            return CallMetaMethod(closure,MT_TYPEOF,1,dest);
        }
    }
    // Numeric values cannot override typeof. Reuse the shared state's pinned
    // strings instead of hashing the same spelling on every type check.
    if(sq_type(obj1) == OT_INTEGER) dest = (*_ss(this)->_types)[0];
    else if(sq_type(obj1) == OT_FLOAT) dest = (*_ss(this)->_types)[1];
    else dest = SQString::Create(_ss(this),GetTypeName(obj1));
    return true;
}

bool SQVM::Init(SQVM *friendvm, SQInteger stacksize)
{
    SQSharedState *ss = _ss(this);
    if(friendvm && stacksize == SQSharedState::ChildStackSlots && ss->_spare_count)
        _stack.swap(ss->_spare_stacks[--ss->_spare_count]);
    else
        _stack.resize(stacksize);
    _alloccallsstacksize = 4;
    _callstackdata.resize(_alloccallsstacksize);
    _callsstacksize = 0;
    _callsstack = &_callstackdata[0];
    SetStackBase(0);
    _top = 0;
    if(!friendvm) {
        _roottable = SQTable::Create(_ss(this), 0);
        sq_base_register(this);
    }
    else {
        _roottable = friendvm->_roottable;
        _errorhandler = friendvm->_errorhandler;
        _debughook = friendvm->_debughook;
        _debughook_native = friendvm->_debughook_native;
        _debughook_closure = friendvm->_debughook_closure;
    }


    return true;
}


bool SQVM::StartCall(SQClosure *closure,SQInteger target,SQInteger args,SQInteger stackbase,bool tailcall)
{
    SQFunctionProto *func = closure->_function;

    SQInteger paramssize = func->_nparameters;
    const SQInteger newtop = stackbase + func->_stacksize;
    SQInteger nargs = args;
    if(func->_varparams)
    {
        paramssize--;
        if (nargs < paramssize) {
            Raise_Error(_SC("wrong number of parameters (%d passed, at least %d required)"),
              (int)nargs, (int)paramssize);
            return false;
        }

        //dumpstack(stackbase);
        SQInteger nvargs = nargs - paramssize;
        SQArray *arr = SQArray::Create(_ss(this),nvargs);
        SQInteger pbase = stackbase+paramssize;
        for(SQInteger n = 0; n < nvargs; n++) {
            arr->_values[n] = _stack._vals[pbase];
            _stack._vals[pbase].Null();
            pbase++;

        }
        _stack._vals[stackbase+paramssize] = arr;
        //dumpstack(stackbase);
    }
    else if (paramssize != nargs) {
        SQInteger ndef = func->_ndefaultparams;
        SQInteger diff;
        if(ndef && nargs < paramssize && (diff = paramssize - nargs) <= ndef) {
            for(SQInteger n = ndef - diff; n < ndef; n++) {
                _stack._vals[stackbase + (nargs++)] = closure->_defaultparams[n];
            }
        }
        else {
            Raise_Error(_SC("wrong number of parameters (%d passed, %d required)"),
              (int)nargs, (int)paramssize);
            return false;
        }
    }

    if(closure->_env) {
        _stack._vals[stackbase] = closure->_env->_obj;
    }

    if(!EnterFrame(stackbase, newtop, tailcall)) return false;

    ci->_closure  = closure;
    ci->_literals = func->_literals;
    ci->_ip       = func->_instructions;
    ci->_target   = (SQInt32)target;

    if (_debughook) {
        CallDebugHook(_SC('c'));
    }

    if (closure->_function->_bgenerator) {
        SQFunctionProto *f = closure->_function;
        SQGenerator *gen = SQGenerator::Create(_ss(this), closure);
        if(!gen->Yield(this,f->_stacksize))
            return false;
        SQObjectPtr temp;
        Return(1, target, temp);
        STK(target) = gen;
    }


    return true;
}

bool SQVM::Return(SQInteger _arg0, SQInteger _arg1, SQObjectPtr &retval)
{
    SQBool    _isroot      = ci->_root;
    SQInteger callerbase   = _stackbase - ci->_prevstkbase;

    if (_debughook) {
        for(SQInteger i=0; i<ci->_ncalls; i++) {
            CallDebugHook(_SC('r'));
        }
    }

    SQObjectPtr *dest;
    if (_isroot) {
        dest = &(retval);
    } else if (ci->_target == -1) {
        dest = NULL;
    } else {
        dest = &_stack._vals[callerbase + ci->_target];
    }
    if (dest) {
        if(_arg0 != 0xFF) {
            *dest = STK(_arg1);
        }
        else {
            dest->Null();
        }
        //*dest = (_arg0 != 0xFF) ? _stack._vals[_stackbase+_arg1] : _null_;
    }
    LeaveFrame();
    return _isroot ? true : false;
}

#define _RET_ON_FAIL(exp) { if(!exp) return false; }

bool SQVM::PLOCAL_INC(SQInteger op,SQObjectPtr &target, SQObjectPtr &a, SQObjectPtr &incr)
{
    SQObjectPtr trg;
    _RET_ON_FAIL(ARITH_OP( op , trg, a, incr));
    target = a;
    a = trg;
    return true;
}

bool SQVM::DerefInc(SQInteger op,SQObjectPtr &target, SQObjectPtr &self, SQObjectPtr &key, SQObjectPtr &incr, bool postfix,SQInteger selfidx)
{
    // A plain integer field needs just one lookup. Do not carry a raw
    // address across a metamethod, a release hook or an epoch change.
    if((sq_type(self) == OT_INSTANCE || (sq_type(self) == OT_TABLE && !_table(self)->_jit_epoch_guard)) &&
       sq_type(key) == OT_STRING && sq_type(incr) == OT_INTEGER &&
       (&target == &key || !ISREFCOUNTED(sq_type(target))) &&
       (op == '+' || op == '-' || op == '*')) {
        SQObjectPtr *field = sq_member_raw_slot(self, key);
        if(field && sq_type(*field) == OT_INTEGER) {
            const SQInteger old = _integer(*field);
            const SQUnsignedInteger x = (SQUnsignedInteger)old, y = (SQUnsignedInteger)_integer(incr);
            const SQInteger result = (SQInteger)(op == '+' ? x + y : op == '-' ? x - y : x * y);
            _integer(*field) = result;
            target = postfix ? old : result;
            return true;
        }
    }
    SQObjectPtr tmp, tself = self, tkey = key;
    if (!Get(tself, tkey, tmp, 0, selfidx)) { return false; }
    _RET_ON_FAIL(ARITH_OP( op , target, tmp, incr))
    if (!Set(tself, tkey, target,selfidx)) { return false; }
    if (postfix) target = tmp;
    return true;
}

#define arg0 (_i_._arg0)
#define sarg0 ((SQInteger)*((const signed char *)&_i_._arg0))
#define arg1 (_i_._arg1)
#define sarg1 (*((const SQInt32 *)&_i_._arg1))
#define arg2 (_i_._arg2)
#define arg3 (_i_._arg3)
#define sarg3 ((SQInteger)*((const signed char *)&_i_._arg3))

SQRESULT SQVM::Suspend()
{
    if (_suspended)
        return sq_throwerror(this, _SC("cannot suspend an already suspended vm"));
    if (_nnativecalls!=2)
        return sq_throwerror(this, _SC("cannot suspend through native calls/metamethods"));
    return SQ_SUSPEND_FLAG;
}


#define _FINISH(howmuchtojump) {jump = howmuchtojump; return true; }
bool SQVM::FOREACH_OP(SQObjectPtr &o1,SQObjectPtr &o2,SQObjectPtr
&o3,SQObjectPtr &o4,SQInteger SQ_UNUSED_ARG(arg_2),int exitpos,int &jump)
{
    SQInteger nrefidx;
    switch(sq_type(o1)) {
    case OT_TABLE:
        if((nrefidx = _table(o1)->Next(false,o4, o2, o3)) == -1) _FINISH(exitpos);
        o4 = (SQInteger)nrefidx; _FINISH(1);
    case OT_ARRAY:
        if((nrefidx = _array(o1)->Next(o4, o2, o3)) == -1) _FINISH(exitpos);
        o4 = (SQInteger) nrefidx; _FINISH(1);
    case OT_STRING:
        if((nrefidx = _string(o1)->Next(o4, o2, o3)) == -1)_FINISH(exitpos);
        o4 = (SQInteger)nrefidx; _FINISH(1);
    case OT_CLASS:
        if((nrefidx = _class(o1)->Next(o4, o2, o3)) == -1)_FINISH(exitpos);
        o4 = (SQInteger)nrefidx; _FINISH(1);
    case OT_USERDATA:
    case OT_INSTANCE:
        if(_delegable(o1)->_delegate) {
            SQObjectPtr itr;
            SQObjectPtr closure;
            if(_delegable(o1)->GetMetaMethod(this, MT_NEXTI, closure)) {
                Push(o1);
                Push(o4);
                if(CallMetaMethod(closure, MT_NEXTI, 2, itr)) {
                    o4 = o2 = itr;
                    if(sq_type(itr) == OT_NULL) _FINISH(exitpos);
                    if(!Get(o1, itr, o3, 0, DONT_FALL_BACK)) {
                        Raise_Error(_SC("_nexti returned an invalid idx")); // cloud be changed
                        return false;
                    }
                    _FINISH(1);
                }
                else {
                    return false;
                }
            }
            Raise_Error(_SC("_nexti failed"));
            return false;
        }
        break;
    case OT_GENERATOR:
        if(_generator(o1)->_state == SQGenerator::eDead) _FINISH(exitpos);
        if(_generator(o1)->_state == SQGenerator::eSuspended) {
            SQInteger idx = 0;
            if(sq_type(o4) == OT_INTEGER) {
                idx = _integer(o4) + 1;
            }
            o2 = idx;
            o4 = idx;
            if(!_generator(o1)->Resume(this, o3)) return false;
            _FINISH(0);
        }
    default:
        Raise_Error(_SC("cannot iterate %s"), GetTypeName(o1));
    }
    return false; //cannot be hit(just to avoid warnings)
}

#define COND_LITERAL (arg3!=0?ci->_literals[arg1]:STK(arg1))

#define SQ_THROW() { goto exception_trap; }

#define _GUARD(exp) { if(!exp) { SQ_THROW();} }

bool SQVM::CLOSURE_OP(SQObjectPtr &target, SQFunctionProto *func,SQInteger boundtarget)
{
    SQInteger nouters;
    SQClosure *closure = SQClosure::Create(_ss(this), func,_table(_roottable)->GetWeakRef(OT_TABLE));
    if((nouters = func->_noutervalues)) {
        for(SQInteger i = 0; i<nouters; i++) {
            SQOuterVar &v = func->_outervalues[i];
            switch(v._type){
            case otLOCAL:
                FindOuter(closure->_outervalues[i], &STK(_integer(v._src)));
                break;
            case otOUTER:
                closure->_outervalues[i] = _closure(ci->_closure)->_outervalues[_integer(v._src)];
                break;
            }
        }
    }
    SQInteger ndefparams;
    if((ndefparams = func->_ndefaultparams)) {
        for(SQInteger i = 0; i < ndefparams; i++) {
            SQInteger spos = func->_defaultparams[i];
            closure->_defaultparams[i] = _stack._vals[_stackbase + spos];
        }
    }
	if (boundtarget != 0xFF) {
		SQObjectPtr &val = _stack._vals[_stackbase + boundtarget];
		SQObjectType t = sq_type(val);
		if (t == OT_TABLE || t == OT_CLASS || t == OT_INSTANCE || t == OT_ARRAY) {
			closure->_env = _refcounted(val)->GetWeakRef(t);
			__ObjAddRef(closure->_env);
		}
		else {
			Raise_Error(_SC("cannot bind a %s as environment object"), IdType2Name(t));
			closure->Release();
			return false;
		}
	}
    target = closure;
    return true;

}


bool SQVM::CLASS_OP(SQObjectPtr &target,SQInteger baseclass,SQInteger attributes)
{
    SQClass *base = NULL;
    SQObjectPtr attrs;
    if(baseclass != -1) {
        if(sq_type(_stack._vals[_stackbase+baseclass]) != OT_CLASS) { Raise_Error(_SC("trying to inherit from a %s"),GetTypeName(_stack._vals[_stackbase+baseclass])); return false; }
        base = _class(_stack._vals[_stackbase + baseclass]);
    }
    if(attributes != MAX_FUNC_STACKSIZE) {
        attrs = _stack._vals[_stackbase+attributes];
    }
    SQObjectPtr newclass = SQClass::Create(_ss(this),base);
    if(sq_type(_class(newclass)->_metamethods[MT_INHERITED]) != OT_NULL) {
        SQObjectPtr closure = _class(newclass)->_metamethods[MT_INHERITED];
        SQObjectPtr ret;
        Push(newclass); Push(attrs);
        if(!CallMetaMethod(closure,MT_INHERITED,2,ret)) {
            return false;
        }
    }
    _class(newclass)->_attributes = attrs;
    target = newclass;
    return true;
}

bool SQVM::IsEqual(const SQObjectPtr &o1,const SQObjectPtr &o2,bool &res)
{
	SQObjectType t1 = sq_type(o1), t2 = sq_type(o2);
    if(t1 == t2) {
		if (t1 == OT_FLOAT) {
			res = (_float(o1) == _float(o2));
		}
        else if(t1 == OT_STRING) {
            res = _rawval(o1) == _rawval(o2) ||
                (_string(o1)->_len == _string(o2)->_len &&
                !memcmp(_stringval(o1), _stringval(o2), sq_rsl(_string(o1)->_len)));
        }
		else {
			res = (_rawval(o1) == _rawval(o2));
		}
    }
    else {
        if(sq_isnumeric(o1) && sq_isnumeric(o2)) {
            res = (tofloat(o1) == tofloat(o2));
        }
        else {
            res = false;
        }
    }
    return true;
}

bool SQVM::IsFalse(SQObjectPtr &o)
{
    // A float needs a numeric comparison for signed zero and for builds
    // where SQFloat is wider than SQInteger. Other tags use the raw word.
    return SQFast::isFalse(o);
}
extern SQInstructionDesc g_InstrDesc[];
#ifdef SQ_ENABLE_JIT
#if defined(__GNUC__) || defined(__clang__)
__attribute__((always_inline))
#endif
static inline SQJitExecResult sq_vm_enter_jit(SQVM *vm, SQObjectPtr &out)
{
    SQFunctionProto *proto = _closure(vm->ci->_closure)->_function;
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
    SQJitContext &ctx = *vm->_sharedstate->_jit_context;
    SQJitProto *jit = proto->_jit;
    if(jit && !jit->_watches_callback && !ctx.collect_stats && !vm->_debughook) {
        if(jit->_eligibility == SQ_JIT_NEVER) {
            // Backoff counts all frame entries, even ones without native code.
            ++ctx.proto_tick;
            return SQ_JIT_EXEC_NOT_EXECUTED;
        }
        // A compiled entry with no pending feedback needs no more heating.
        // Count its frame as usual, including the exact retry boundary.
        if(jit->_entry && !jit->_feedback && ctx.enabled &&
           jit->_guard_backoff_until > 0 && ctx.proto_tick < jit->_guard_backoff_until - 1) {
            ++jit->_hot_count;
            ++ctx.proto_tick;
            return SQ_JIT_EXEC_NOT_EXECUTED;
        }
    }
#endif
    sqjit_on_function_enter(vm, proto);
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
    // Heating may have installed an entry on this call.
    if(proto->_jit && !proto->_jit->_entry && !ctx.collect_stats && !vm->_debughook) {
        ++ctx.proto_tick;
        return SQ_JIT_EXEC_NOT_EXECUTED;
    }
#endif
    return sqjit_try_execute_current(vm, out);
}
#endif

#if defined(SQ_ENABLE_JIT) && (SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE)
// Select once per VM entry. Keep the processing of native call sites and
// loop backedges out of the interpreter when runtime compilation is off.
bool SQVM::Execute(SQObjectPtr &closure, SQInteger nargs, SQInteger stackbase,SQObjectPtr &outres, SQBool raiseerror,ExecutionType et)
{
    if(sqjit_runtime_enabled(this))
        return ExecuteImpl<true>(closure, nargs, stackbase, outres, raiseerror, et);
    return ExecuteImpl<false>(closure, nargs, stackbase, outres, raiseerror, et);
}

template<bool jit_enabled>
#endif
#if defined(SQ_VM_THREADED) && defined(__GNUC__) && !defined(__clang__)
// Keep per-opcode dispatch branches distinct; merging them defeats threading.
__attribute__((optimize("no-crossjumping", "no-tree-tail-merge")))
#endif
#if defined(SQ_ENABLE_JIT) && (SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE)
bool SQVM::ExecuteImpl(SQObjectPtr &closure, SQInteger nargs, SQInteger stackbase,SQObjectPtr &outres, SQBool raiseerror,ExecutionType et)
#else
bool SQVM::Execute(SQObjectPtr &closure, SQInteger nargs, SQInteger stackbase,SQObjectPtr &outres, SQBool raiseerror,ExecutionType et)
#endif
{
    if ((_nnativecalls + 1) > MAX_NATIVE_CALLS) { Raise_Error(_SC("Native stack overflow")); return false; }
    _nnativecalls++;
    AutoDec ad(&_nnativecalls);
    SQInteger traps = 0;
    CallInfo *prevci = ci;
#ifdef SQ_ENABLE_JIT
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
    SQJitDispatch *sites = nullptr;
    if(jit_enabled) {
        auto &cache = _sharedstate->_jit_context->dispatch;
        if(!cache) cache.reset(new (std::nothrow) SQJitDispatch());
        sites = cache.get();
    }
    const bool force_osr = jit_enabled && sqjit_hot_threshold(this) <= 1;
#else
    const bool jit_enabled = sqjit_runtime_enabled(this);
#endif
#endif
#ifdef SQ_VM_THREADED
    SQInstruction *instruction = NULL;
#define SQ_VM_LABEL(op) &&sq_op_##op,
    static void *const dispatch[] = { SQ_VM_OPS(SQ_VM_LABEL) };
    static_assert(sizeof(dispatch)/sizeof(dispatch[0]) == _OP_CLOSE + 1,
        "update threaded dispatch for new opcodes");
#undef SQ_VM_LABEL
#endif

    switch(et) {
        case ET_CALL: {
            temp_reg = closure;
            if(!StartCall(_closure(temp_reg), _top - nargs, nargs, stackbase, false)) {
                //call the handler if there are no calls in the stack, if not relies on the previous node
                if(ci == NULL) CallErrorHandler(_lasterror);
                return false;
            }
            if(ci == prevci) {
                outres = STK(_top-nargs);
                return true;
            }
            ci->_root = SQTrue;
#ifdef SQ_ENABLE_JIT
            if(jit_enabled) {
                switch(sq_vm_enter_jit(this, outres)) {
                    case SQ_JIT_EXEC_ROOT_RETURNED:
                        return true;
                    case SQ_JIT_EXEC_FRAME_RETURNED:
                        return false;
                    case SQ_JIT_EXEC_ERROR:
                        SQ_THROW();
                    case SQ_JIT_EXEC_RESUMED:
                    case SQ_JIT_EXEC_NOT_EXECUTED:
                        break;
                }
            }
#endif
                      }
            break;
        case ET_RESUME_GENERATOR:
            if(!_generator(closure)->Resume(this, outres)) {
                if(ci == NULL) CallErrorHandler(_lasterror);
                return false;
            }
            ci->_root = SQTrue;
            traps += ci->_etraps;
            break;
        case ET_RESUME_VM:
        case ET_RESUME_THROW_VM:
            traps = _suspended_traps;
            ci->_root = _suspended_root;
            _suspended = SQFalse;
            if(et  == ET_RESUME_THROW_VM) { SQ_THROW(); }
            break;
    }

exception_restore:
    //
    {
        for(;;)
        {
#ifdef SQGI_ENABLE_LLVM_SQUIRREL
            SQFunctionProto *llvm_proto = _closure(ci->_closure)->_function;
            if(llvm_proto->_llvm_entry && !_debughook) {
                int pc = llvm_proto->_llvm_entry(this, (int)(ci->_ip - llvm_proto->_instructions));
                if(pc < 0) { SQ_THROW(); }
                ci->_ip = llvm_proto->_instructions + pc;
            }
#endif
#ifdef SQ_VM_THREADED
            instruction = ci->_ip;
#define SQ_VM_LOCAL_NEXT(op) goto sq_local_##op
#else
            SQInstruction *instruction = ci->_ip;
#define SQ_VM_LOCAL_NEXT(op) goto sq_local_dispatch
sq_local_dispatch:
#endif
#define _i_ (*instruction)
#if defined(SQGI_ENABLE_LLVM_SQUIRREL)
#define SQ_VM_LOCAL(op) false
#elif !defined(SQ_ENABLE_JIT)
#define SQ_VM_LOCAL(op) SQFast::step<op>(this, instruction, next, false)
#elif SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
#define SQ_VM_LOCAL(op) SQFast::step<op>(this, instruction, next, jit_enabled)
#else
#define SQ_VM_LOCAL(op) (!jit_enabled && SQFast::step<op>(this, instruction, next, false))
#endif
// Only non-reentrant instructions can advance the local cursor. A miss
// publishes the usual next PC before the generic handler can call out,
// move the stack, observe a loop entry, or transfer control to another frame.
#define SQ_VM_CASE(op) SQ_VM_TARGET(op) { \
                SQInstruction *next = instruction + 1; \
                if(SQ_VM_LOCAL(op)) { instruction = next; SQ_VM_LOCAL_NEXT(op); } \
                ci->_ip = next; \
            }
            //dumpstack(_stackbase);
            //scprintf("\n[%d] %s %d %d %d %d\n",ci->_ip-_closure(ci->_closure)->_function->_instructions,g_InstrDesc[_i_.op].name,arg0,arg1,arg2,arg3);
            switch(_i_.op)
            {
            SQ_VM_CASE(_OP_LINE) if (_debughook) CallDebugHook(_SC('l'),arg1); SQ_VM_NEXT(_OP_LINE);
            SQ_VM_CASE(_OP_LOAD) TARGET = ci->_literals[arg1]; SQ_VM_NEXT(_OP_LOAD);
            SQ_VM_CASE(_OP_LOADINT)
#ifndef _SQ64
                TARGET = (SQInteger)arg1; SQ_VM_NEXT(_OP_LOADINT);
#else
                TARGET = (SQInteger)((SQInt32)arg1); SQ_VM_NEXT(_OP_LOADINT);
#endif
            SQ_VM_CASE(_OP_LOADFLOAT) TARGET = *((const SQFloat *)&arg1); SQ_VM_NEXT(_OP_LOADFLOAT);
            SQ_VM_CASE(_OP_DLOAD) TARGET = ci->_literals[arg1]; STK(arg2) = ci->_literals[arg3];SQ_VM_NEXT(_OP_DLOAD);
            SQ_VM_CASE(_OP_TAILCALL){
                SQObjectPtr &t = STK(arg1);
#ifdef SQ_ENABLE_JIT
                if(SQJitFeedback *fb = SQ_JIT_FB_CUR()) sqjit_feedback_record_call(fb, SQ_JIT_FB_IP(), t, STK(arg2));
#endif
                if (sq_type(t) == OT_CLOSURE
                    && (!_closure(t)->_function->_bgenerator)){
                    SQObjectPtr clo = t;
                    SQInteger last_top = _top;
                    if(_openouters) CloseOuters(Registers());
                    for (SQInteger i = 0; i < arg3; i++) STK(i) = STK(arg2 + i);
                    _GUARD(StartCall(_closure(clo), ci->_target, arg3, _stackbase, true));
                    if (last_top >= _top) {
                        _top = last_top;
                    }
#ifdef SQ_ENABLE_JIT
                    // Tail calls have entered the callee just like ordinary
                    // calls. Heat and execute that real frame too; otherwise a
                    // function reached only through tail calls never compiles.
                    if(jit_enabled) switch(sq_vm_enter_jit(this, outres)) {
                        case SQ_JIT_EXEC_ROOT_RETURNED:
                            return true;
                        case SQ_JIT_EXEC_FRAME_RETURNED:
                            SQ_VM_NEXT(_OP_TAILCALL);
                        case SQ_JIT_EXEC_ERROR:
                            SQ_THROW();
                        case SQ_JIT_EXEC_RESUMED:
                        case SQ_JIT_EXEC_NOT_EXECUTED:
                            break;
                    }
#endif
                    SQ_VM_NEXT(_OP_TAILCALL);
                }
                              }
            SQ_VM_CASE(_OP_CALL) {
                    SQObjectPtr clo = STK(arg1);
#ifdef SQ_ENABLE_JIT
                    if(SQJitFeedback *fb = SQ_JIT_FB_CUR()) sqjit_feedback_record_call(fb, SQ_JIT_FB_IP(), clo, STK(arg2));
#endif
                    switch (sq_type(clo)) {
                    case OT_CLOSURE:
#ifdef SQ_ENABLE_JIT
                        {
                            SQClosure *jitclosure = _closure(clo);
                            SQFunctionProto *jitproto = jitclosure->_function;
                            if(jit_enabled && jitproto && jitproto->_jit && jitproto->_jit->_entry) {
                                if(sqjit_try_execute_vm_call(this, jitclosure, _i_)) {
                                    SQ_VM_NEXT(_OP_CALL);
                                }
                            }
                        }
#endif
                        _GUARD(StartCall(_closure(clo), sarg0, arg3, _stackbase+arg2, false));
#ifdef SQ_ENABLE_JIT
                        if(jit_enabled) {
                            switch(sq_vm_enter_jit(this, outres)) {
                                case SQ_JIT_EXEC_ROOT_RETURNED:
                                    return true;
                                case SQ_JIT_EXEC_FRAME_RETURNED:
                                    SQ_VM_NEXT(_OP_CALL);
                                case SQ_JIT_EXEC_ERROR:
                                    SQ_THROW();
                                case SQ_JIT_EXEC_RESUMED:
                                case SQ_JIT_EXEC_NOT_EXECUTED:
                                    break;
                            }
                        } else
#endif
                        if(const auto *scan = _closure(clo)->_function->_byte_scan.get()) {
                            scan->TryEntry(this, _closure(clo));
                        }
                        SQ_VM_NEXT(_OP_CALL);
                    case OT_NATIVECLOSURE: {
                        const auto *native = _nativeclosure(clo);
                        const SQBuiltin builtin = native->_builtin;
                        if(arg3 == 1 && native->IsLengthFor(sq_type(STK(arg2)))) {
                            SQObjectPtr &self = STK(arg2);
                            switch(sq_type(self)) {
                            case OT_ARRAY:
                                if(sarg0 != -1) {
                                    TARGET = _array(self)->Size();
                                }
                                SQ_VM_NEXT(_OP_CALL);
                            case OT_TABLE:
                                if(sarg0 != -1) {
                                    TARGET = _table(self)->CountUsed();
                                }
                                SQ_VM_NEXT(_OP_CALL);
                            case OT_STRING:
                                if(sarg0 != -1) {
                                    TARGET = _string(self)->_len;
                                }
                                SQ_VM_NEXT(_OP_CALL);
                            default:
                                break;
                            }
                        }
                        if(arg3 == 2 && builtin == SQBuiltin::Append) {
                            SQObjectPtr &self = STK(arg2);
                            if(sq_type(self) == OT_ARRAY) {
                                _array(self)->Append(STK(arg2 + 1));
                                if(sarg0 != -1) {
                                    TARGET = self;
                                }
                                SQ_VM_NEXT(_OP_CALL);
                            }
                        }
                        if((arg3 == 2 || arg3 == 3) && builtin == SQBuiltin::Find) {
                            SQObjectPtr &self = STK(arg2);
                            SQObjectPtr &sub = STK(arg2 + 1);
                            if(sq_type(self) == OT_STRING && sq_type(sub) == OT_STRING &&
                                (arg3 == 2 || sq_type(STK(arg2 + 2)) == OT_INTEGER)) {
                                SQInteger start_idx = arg3 == 3 ? _integer(STK(arg2 + 2)) : 0;
                                SQInteger hlen = _string(self)->_len;
                                if(start_idx >= 0 && start_idx < hlen) {
                                    const SQChar *hay = _stringval(self);
                                    const SQChar *needle = _stringval(sub);
                                    SQInteger nlen = _string(sub)->_len;
                                    const SQChar *ret = (nlen == 1 && needle[0] != _SC('\0'))
                                        ? scstrchr(hay + start_idx, needle[0])
                                        : scstrstr(hay + start_idx, needle);
                                    if(sarg0 != -1) {
                                        if(ret) {
                                            SQInteger found = (SQInteger)(ret - hay);
                                            TARGET = found;
                                        } else {
                                            TARGET.Null();
                                        }
                                    }
                                } else if(sarg0 != -1) {
                                    TARGET.Null();
                                }
                                SQ_VM_NEXT(_OP_CALL);
                            }
                        }
                        if((arg3 == 2 || arg3 == 3) && builtin == SQBuiltin::Slice) {
                            SQObjectPtr &self = STK(arg2);
                            if(sq_type(self) == OT_STRING && sq_type(STK(arg2 + 1)) == OT_INTEGER &&
                                (arg3 == 2 || sq_type(STK(arg2 + 2)) == OT_INTEGER)) {
                                SQInteger slen = _string(self)->_len;
                                SQInteger sidx = _integer(STK(arg2 + 1));
                                SQInteger eidx = arg3 == 3 ? _integer(STK(arg2 + 2)) : slen;
                                if(sidx < 0) sidx += slen;
                                if(eidx < 0) eidx += slen;
                                if(sidx >= 0 && eidx >= sidx && eidx <= slen) {
                                    if(sarg0 != -1) TARGET = _string(self)->Slice(sidx, eidx-sidx);
                                    SQ_VM_NEXT(_OP_CALL);
                                }
                            }
                        }
                        if(arg3 == 1 && (builtin == SQBuiltin::Lower || builtin == SQBuiltin::Upper) &&
                           sq_type(STK(arg2)) == OT_STRING) {
                            if(sarg0 != -1) {
                                auto input = _string(STK(arg2));
                                TARGET = input->ChangeCase(0, input->_len, builtin == SQBuiltin::Upper);
                            }
                            SQ_VM_NEXT(_OP_CALL);
                        }
                        if(arg3 == 1 && builtin == SQBuiltin::ToString) {
                            SQObjectPtr &self = STK(arg2);
                            if(sq_type(self) == OT_INTEGER) {
                                if(sarg0 != -1) {
                                    SQInteger val = _integer(self);
                                    if((SQUnsignedInteger)val < 100) {
                                        TARGET = _ss(this)->GetSmallIntString(val);
                                    } else {
                                        SQChar buffer[NUMBER_MAX_CHAR + 1];
                                        SQInteger length;
                                        const SQChar *digits = IntegerString(val, buffer + NUMBER_MAX_CHAR, length);
                                        SQString *res = SQString::CreateUninterned(_ss(this), length, length);
                                        memcpy(res->_val, digits, sq_rsl(length));
                                        TARGET = res;
                                    }
                                }
                                SQ_VM_NEXT(_OP_CALL);
                            }
                            if(sq_type(self) == OT_STRING) {
                                if(sarg0 != -1) {
                                    TARGET = self;
                                }
                                SQ_VM_NEXT(_OP_CALL);
                            }
                        }
                        bool suspend;
						bool tailcall;
                        _GUARD(CallNative(_nativeclosure(clo), arg3, _stackbase+arg2, clo, (SQInt32)sarg0, suspend, tailcall));
                        if(suspend){
                            _suspended = SQTrue;
                            _suspended_target = sarg0;
                            _suspended_root = ci->_root;
                            _suspended_traps = traps;
                            outres = clo;
                            return true;
                        }
                        if(sarg0 != -1 && !tailcall) {
                            STK(arg0) = clo;
                        }
                                           }
                        SQ_VM_NEXT(_OP_CALL);
                    case OT_CLASS:{
                        SQObjectPtr inst;
                        _GUARD(CreateClassInstance(_class(clo),inst,clo));
                        if(sarg0 != -1) {
                            STK(arg0) = inst;
                        }
                        SQInteger stkbase;
                        switch(sq_type(clo)) {
                            case OT_CLOSURE:
                                stkbase = _stackbase+arg2;
                                _stack._vals[stkbase] = inst;
                                _GUARD(StartCall(_closure(clo), -1, arg3, stkbase, false));
#if defined(SQ_ENABLE_JIT) && SQJIT_HAS_X64_NATIVE
                                // StartCall has installed the receiver and expanded defaults.
                                // A generator has already left the frame at this point.
                                if(jit_enabled && !_closure(clo)->_function->_bgenerator && !_debughook)
                                    sqjit_try_initializer(this, _closure(clo)->_function, outres);
#endif
                                break;
                            case OT_NATIVECLOSURE:
                                bool dummy;
                                stkbase = _stackbase+arg2;
                                _stack._vals[stkbase] = inst;
                                _GUARD(CallNative(_nativeclosure(clo), arg3, stkbase, clo, -1, dummy, dummy));
                                break;
                            default: break; //shutup GCC 4.x
                        }
                        }
                        break;
                    case OT_TABLE:
                    case OT_USERDATA:
                    case OT_INSTANCE:{
                        SQObjectPtr closure;
                        if(_delegable(clo)->_delegate && _delegable(clo)->GetMetaMethod(this,MT_CALL,closure)) {
                            if(_top + arg3 + 1 + MIN_STACK_OVERHEAD > (SQInteger)_stack.size()) {
                                if(_nmetamethodscall) {
                                    Raise_Error(_SC("stack overflow, cannot resize stack while in a metamethod"));
                                    SQ_THROW();
                                }
                                ResizeStack(_top + arg3 + 1 + (MIN_STACK_OVERHEAD << 2));
                            }
                            Push(clo);
                            for (SQInteger i = 0; i < arg3; i++) Push(STK(arg2 + i));
                            if(!CallMetaMethod(closure, MT_CALL, arg3+1, clo)) SQ_THROW();
                            if(sarg0 != -1) {
                                STK(arg0) = clo;
                            }
                            break;
                        }

                        //Raise_Error(_SC("attempt to call '%s'"), GetTypeName(clo));
                        //SQ_THROW();
                      }
                    default:
                        Raise_Error(_SC("attempt to call '%s'"), GetTypeName(clo));
                        SQ_THROW();
                    }
                }
                  SQ_VM_NEXT(_OP_CALL);
            // Dynamic keys share the generic handler with literal calls.
            SQ_VM_TARGET(_OP_PREPCALL)
            SQ_VM_CASE(_OP_PREPCALLK) {
                    SQObjectPtr &key = _i_.op == _OP_PREPCALLK?(ci->_literals)[arg1]:STK(arg1);
                    SQObjectPtr &o = STK(arg2);
                    if(_i_.op == _OP_PREPCALLK && sq_type(o) == OT_STRING && sq_type(key) == OT_STRING) {
                        // A string can only resolve a named method through its
                        // default delegate. Probe the live slot, including weak
                        // references. Missing names still use normal lookup.
                        SQObjectPtr *slot = _table(_ss(this)->_string_default_delegate)->GetRawSlot(key);
                        if(slot) {
                            temp_reg = _realval(*slot);
                            STK(arg3) = o;
                            _Swap(TARGET, temp_reg);
                            if(_string(key) == _string(_ss(this)->_array_len_key)
#ifdef SQ_ENABLE_JIT
                               && !SQ_JIT_FB_CUR()
#endif
                            ) sq_vm_try_length(this, _i_);
                            SQ_VM_NEXT(_OP_PREPCALLK);
                        }
                    }
                    if(_i_.op == _OP_PREPCALLK && sq_type(o) == OT_ARRAY && sq_type(key) == OT_STRING) {
                        SQString *keystr = _string(key);
                        SQSharedState *ss = _ss(this);
                        if(keystr == _string(ss->_array_len_key)) {
                            STK(arg3) = o;
                            TARGET = ss->_array_len_closure;
#ifdef SQ_ENABLE_JIT
                            if(!SQ_JIT_FB_CUR())
#endif
                                sq_vm_try_length(this, _i_);
                            SQ_VM_NEXT(_OP_PREPCALLK);
                        }
                        if(keystr == _string(ss->_array_push_key)) {
                            STK(arg3) = o;
                            TARGET = ss->_array_push_closure;
                            SQ_VM_NEXT(_OP_PREPCALLK);
                        }
                        if(keystr == _string(ss->_array_append_key)) {
                            STK(arg3) = o;
                            TARGET = ss->_array_append_closure;
                            SQ_VM_NEXT(_OP_PREPCALLK);
                        }
                    }
#if defined(SQ_ENABLE_JIT) && (SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE)
                    if(sites && _i_.op == _OP_PREPCALLK && sites->Read(ci->_ip, o, key, temp_reg)) {
                        STK(arg3) = o;
                        _Swap(TARGET,temp_reg);
                        SQ_VM_NEXT(_OP_PREPCALLK);
                    }
#endif
                    SQFunctionProto *func = _closure(ci->_closure)->_function;
                    SQMemberCache *member_cache = _i_.op == _OP_PREPCALLK ?
                        func->MemberCacheAt(ci->_ip - 1 - func->_instructions) : NULL;
                    if(member_cache &&
                        (sq_member_cache_hit(member_cache, o, key, temp_reg, _ss(this)) ||
                        sq_member_cache_fill(member_cache, o, key, temp_reg, _ss(this)))) {
                        STK(arg3) = o;
                        _Swap(TARGET,temp_reg);
#if defined(SQ_ENABLE_JIT) && (SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE)
                        if(sites) sites->Learn(ci->_ip, member_cache);
#endif
                        if(member_cache->_kind == SQ_MEMBER_CACHE_NUMBER_DELEGATE_SLOT
#ifdef SQ_ENABLE_JIT
                           && !SQ_JIT_FB_CUR()
#endif
                        ) sq_vm_try_number_call(this, _i_);
                        SQ_VM_NEXT(_OP_PREPCALLK);
                    }
                    SQObjectPtr recv = o, k = key;
                    if (!Get(recv, k, temp_reg,0,arg2)) {
                        SQ_THROW();
                    }
                    STK(arg3) = recv;
                    _Swap(TARGET,temp_reg);//TARGET = temp_reg;
                }
                SQ_VM_NEXT(_OP_PREPCALLK);
            SQ_VM_CASE(_OP_GETK)
                {
                SQObjectPtr &key = ci->_literals[arg1];
                SQObjectPtr &recv = STK(arg2);
#if defined(SQ_ENABLE_JIT) && (SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE)
                if(sites && sites->Read(ci->_ip, recv, key, temp_reg)) {
                    _Swap(TARGET,temp_reg);
                    SQ_VM_NEXT(_OP_GETK);
                }
#endif
                if(sq_type(key) == OT_INTEGER) {
                    SQInteger index = _integer(key);
                    if(sq_type(recv) == OT_ARRAY) {
                        SQArray *arr = _array(recv);
                        if((SQUnsignedInteger)index < (SQUnsignedInteger)arr->Size()) {
                            const SQObjectPtr &val = arr->_values[index];
#ifdef SQ_ENABLE_JIT
                            if(SQJitFeedback *fb = SQ_JIT_FB_CUR()) sqjit_feedback_record_member_get(fb, SQ_JIT_FB_IP(), recv, key, _realval(val));
#endif
                            if(!ISREFCOUNTED(sq_type(val)) && !ISREFCOUNTED(sq_type(TARGET)) && !ISREFCOUNTED(sq_type(temp_reg))) {
                                TARGET = val;
                                SQ_VM_NEXT(_OP_GETK);
                            }
                            temp_reg = _realval(val);
                            _Swap(TARGET, temp_reg);
                            SQ_VM_NEXT(_OP_GETK);
                        }
                    } else if(sq_type(recv) == OT_STRING) {
                        SQString *str = _string(recv);
                        if((SQUnsignedInteger)index < (SQUnsignedInteger)str->_len) {
                            SQInteger ch = (SQInteger)((SQUnsignedInteger)(unsigned char)str->_val[index]);
                            if(!ISREFCOUNTED(sq_type(TARGET)) && !ISREFCOUNTED(sq_type(temp_reg))) {
                                TARGET = ch;
                                SQ_VM_NEXT(_OP_GETK);
                            }
                            temp_reg = ch;
                            _Swap(TARGET, temp_reg);
                            SQ_VM_NEXT(_OP_GETK);
                        }
                    }
                }
                SQFunctionProto *func = _closure(ci->_closure)->_function;
                SQMemberCache *member_cache = func->MemberCacheAt(ci->_ip - 1 - func->_instructions);
                // The common field read does not need to probe all delegate
                // and method kinds. Read the current instance after checking
                // its exact class and the cached index.
                if(sq_type(recv) == OT_INSTANCE && member_cache &&
                   member_cache->_kind == SQ_MEMBER_CACHE_INSTANCE_FIELD &&
                   sq_type(member_cache->_owner) == OT_CLASS &&
                   _instance(recv)->_class == _class(member_cache->_owner) &&
                   (SQUnsignedInteger)member_cache->_index < _instance(recv)->_class->_defaultvalues.size()) {
                    temp_reg = _realval(_instance(recv)->_values[member_cache->_index]);
                }
                else if(!(member_cache &&
                    (sq_member_cache_hit(member_cache, recv,
                    key, temp_reg, _ss(this)) ||
                    sq_member_cache_fill(member_cache, recv,
                    key, temp_reg, _ss(this)))) &&
                    !Get(recv, key, temp_reg, 0,arg2)) {
                    SQ_THROW();
                }
#ifdef SQ_ENABLE_JIT
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
                if(sites) sites->Learn(ci->_ip, member_cache);
#endif
                if(SQJitFeedback *fb = SQ_JIT_FB_CUR()) sqjit_feedback_record_member_get(fb, SQ_JIT_FB_IP(), recv, key, temp_reg);
#endif
                _Swap(TARGET,temp_reg);//TARGET = temp_reg;
                }
                SQ_VM_NEXT(_OP_GETK);
            SQ_VM_CASE(_OP_MOVE) TARGET = STK(arg1); SQ_VM_NEXT(_OP_MOVE);
            SQ_VM_CASE(_OP_NEWSLOT)
                // Plain tables need no _newslot lookup. SQTable still
                // performs duplicate replacement and delegate epoch updates.
                if(sq_type(STK(arg1)) == OT_TABLE && !_table(STK(arg1))->_delegate && sq_type(STK(arg2)) != OT_NULL) {
                    _table(STK(arg1))->NewSlot(STK(arg2), STK(arg3));
                } else {
                    _GUARD(NewSlot(STK(arg1), STK(arg2), STK(arg3), false));
                }
                if(arg0 != 0xFF) TARGET = STK(arg3);
                SQ_VM_NEXT(_OP_NEWSLOT);
            SQ_VM_CASE(_OP_DELETE) _GUARD(DeleteSlot(STK(arg1), STK(arg2), TARGET)); SQ_VM_NEXT(_OP_DELETE);
            SQ_VM_CASE(_OP_SET) {
                SQObjectPtr *slot = NULL;
                if(sq_type(STK(arg1)) == OT_ARRAY && sq_type(STK(arg2)) == OT_INTEGER) {
                    SQArray *array = _array(STK(arg1));
                    SQInteger index = _integer(STK(arg2));
                    if((SQUnsignedInteger)index < (SQUnsignedInteger)array->Size()) slot = &array->_values[index];
                }
                // Guarded tables must run SQTable::Set to refresh cached
                // default methods as well as invalidate native code.
                else if(sq_type(STK(arg1)) != OT_TABLE || !_table(STK(arg1))->_jit_epoch_guard)
                    slot = sq_member_raw_slot(STK(arg1), STK(arg2));
                // Existing fields have ordinary assignment semantics. Missing
                // fields and other receivers still use delegation/metamethods.
                if(slot) {
                    *slot = STK(arg3);
                }
                else if(!Set(STK(arg1), STK(arg2), STK(arg3),arg1)) { SQ_THROW(); }
#ifdef SQ_ENABLE_JIT
                if(SQJitFeedback *fb = SQ_JIT_FB_CUR()) sqjit_feedback_record_member_set(fb, SQ_JIT_FB_IP(), STK(arg1), STK(arg2), STK(arg3));
#endif
                if(arg0 != 0xFF) TARGET = STK(arg3);
                SQ_VM_NEXT(_OP_SET);
            }
            SQ_VM_CASE(_OP_GET) {
                if(sq_type(STK(arg2)) == OT_INTEGER) {
                    SQInteger index = _integer(STK(arg2));
                    if(sq_type(STK(arg1)) == OT_ARRAY) {
                        SQArray *arr = _array(STK(arg1));
                        if((SQUnsignedInteger)index < (SQUnsignedInteger)arr->Size()) {
                            const SQObjectPtr &val = arr->_values[index];
#ifdef SQ_ENABLE_JIT
                            if(SQJitFeedback *fb = SQ_JIT_FB_CUR()) sqjit_feedback_record_member_get(fb, SQ_JIT_FB_IP(), STK(arg1), STK(arg2), _realval(val));
#endif
                            if(!ISREFCOUNTED(sq_type(val)) && !ISREFCOUNTED(sq_type(TARGET)) && !ISREFCOUNTED(sq_type(temp_reg))) {
                                TARGET = val;
                                SQ_VM_NEXT(_OP_GET);
                            }
                            temp_reg = _realval(val);
                            _Swap(TARGET, temp_reg);
                            SQ_VM_NEXT(_OP_GET);
                        }
                    } else if(sq_type(STK(arg1)) == OT_STRING) {
                        SQString *str = _string(STK(arg1));
                        if((SQUnsignedInteger)index < (SQUnsignedInteger)str->_len) {
                            SQInteger ch = (SQInteger)((SQUnsignedInteger)(unsigned char)str->_val[index]);
                            if(!ISREFCOUNTED(sq_type(TARGET)) && !ISREFCOUNTED(sq_type(temp_reg))) {
                                TARGET = ch;
                            } else {
                                temp_reg = ch;
                                _Swap(TARGET, temp_reg);
                            }
                            if(arg3 && !_debughook && !ISREFCOUNTED(sq_type(temp_reg))
#ifdef SQ_ENABLE_JIT
                               && !SQ_JIT_FB_CUR()
#endif
                            ) {
                                if(int n = SQByteLoad(arg3).Try(&_i_, Registers(), index)) {
                                    ci->_ip += 6*(n-1);
#ifdef SQ_ENABLE_JIT
                                    if(jit_enabled && _sharedstate->_jit_context->collect_stats)
                                        _sharedstate->_jit_context->Diagnostics().total.byte_load_bytes += n;
#endif
                                }
                            }
                            SQ_VM_NEXT(_OP_GET);
                        }
                    }
                }
                // Dynamic table keys and instance fields need no VM fallback
                // when the slot already exists. Retain/dereference the value
                // before replacing TARGET, which may itself own the receiver.
                SQObjectPtr *slot = sq_member_raw_slot(STK(arg1), STK(arg2));
                if(slot) temp_reg = _realval(*slot);
                else if(!Get(STK(arg1), STK(arg2), temp_reg, 0,arg1)) { SQ_THROW(); }
#ifdef SQ_ENABLE_JIT
                if(SQJitFeedback *fb = SQ_JIT_FB_CUR()) sqjit_feedback_record_member_get(fb, SQ_JIT_FB_IP(), STK(arg1), STK(arg2), temp_reg);
#endif
                _Swap(TARGET,temp_reg);
                SQ_VM_NEXT(_OP_GET);
            }
            SQ_VM_CASE(_OP_EQ){
                const SQObjectPtr &o1 = STK(arg2), &o2 = COND_LITERAL;
#ifdef SQ_ENABLE_JIT
                if(SQJitFeedback *fb = SQ_JIT_FB_CUR()) sqjit_feedback_record_arith(fb, SQ_JIT_FB_IP(), o1, o2);
#endif
                if((sq_type(o1) | sq_type(o2)) == OT_INTEGER) {
                    TARGET = (_integer(o1) == _integer(o2));
                    SQ_VM_NEXT(_OP_EQ);
                }
                bool res;
                if(!IsEqual(o1, o2, res)) { SQ_THROW(); }
                TARGET = res?true:false;
                }SQ_VM_NEXT(_OP_EQ);
            SQ_VM_CASE(_OP_NE){
                const SQObjectPtr &o1 = STK(arg2), &o2 = COND_LITERAL;
#ifdef SQ_ENABLE_JIT
                if(SQJitFeedback *fb = SQ_JIT_FB_CUR()) sqjit_feedback_record_arith(fb, SQ_JIT_FB_IP(), o1, o2);
#endif
                if((sq_type(o1) | sq_type(o2)) == OT_INTEGER) {
                    TARGET = (_integer(o1) != _integer(o2));
                    SQ_VM_NEXT(_OP_NE);
                }
                bool res;
                if(!IsEqual(o1, o2, res)) { SQ_THROW(); }
                TARGET = (!res)?true:false;
                } SQ_VM_NEXT(_OP_NE);
            SQ_VM_CASE(_OP_ADD) { SQ_JIT_FB_ARITH(STK(arg2), STK(arg1)); _ARITH_(+,TARGET,STK(arg2),STK(arg1)); } SQ_VM_NEXT(_OP_ADD);
            SQ_VM_CASE(_OP_SUB) { SQ_JIT_FB_ARITH(STK(arg2), STK(arg1)); _ARITH_(-,TARGET,STK(arg2),STK(arg1)); } SQ_VM_NEXT(_OP_SUB);
            SQ_VM_CASE(_OP_MUL) { SQ_JIT_FB_ARITH(STK(arg2), STK(arg1)); _ARITH_(*,TARGET,STK(arg2),STK(arg1)); } SQ_VM_NEXT(_OP_MUL);
            SQ_VM_CASE(_OP_DIV) { SQ_JIT_FB_ARITH(STK(arg2), STK(arg1)); _ARITH_NOZERO(/,TARGET,STK(arg2),STK(arg1),_SC("division by zero")); } SQ_VM_NEXT(_OP_DIV);
            SQ_VM_CASE(_OP_MOD)
                SQ_JIT_FB_ARITH(STK(arg2), STK(arg1));
                if((sq_type(STK(arg2)) | sq_type(STK(arg1))) == OT_INTEGER) {
                    SQInteger divisor = _integer(STK(arg1));
                    if(divisor == 0) { Raise_Error(_SC("modulo by zero")); SQ_THROW(); }
                    // INT64_MIN % -1 is zero mathematically, but C++ signed
                    // remainder overflows. This also handles aliased targets.
                    TARGET = divisor == -1 ? (SQInteger)0 : _integer(STK(arg2)) % divisor;
                }
                else { _GUARD(ARITH_OP('%',TARGET,STK(arg2),STK(arg1))); }
                SQ_VM_NEXT(_OP_MOD);
            SQ_VM_CASE(_OP_BITW) {
                const SQObjectPtr &left = STK(arg2), &right = STK(arg1);
                if((sq_type(left) | sq_type(right)) == OT_INTEGER &&
                    sq_vm_integer_bitwise(arg3, _integer(left), _integer(right), TARGET)) {
                    SQ_VM_NEXT(_OP_BITW);
                }
                _GUARD(BW_OP(arg3, TARGET, left, right));
            } SQ_VM_NEXT(_OP_BITW);
            SQ_VM_CASE(_OP_RETURN)
#ifdef SQ_ENABLE_JIT
                if(SQJitFeedback *fb = SQ_JIT_FB_CUR()) { SQObjectPtr _ret_null; sqjit_feedback_record_return(fb, arg0 != 0xFF ? STK(arg1) : _ret_null); }
#endif
                if((ci)->_generator) {
                    (ci)->_generator->Kill();
                }
                if(Return(arg0, arg1, temp_reg)){
                    assert(traps==0);
                    //outres = temp_reg;
                    _Swap(outres,temp_reg);
                    return true;
                }
                SQ_VM_NEXT(_OP_RETURN);
            SQ_VM_CASE(_OP_LOADNULLS){ for(SQInt32 n=0; n < arg1; n++) STK(arg0+n).Null(); }SQ_VM_NEXT(_OP_LOADNULLS);
            SQ_VM_CASE(_OP_LOADROOT)  {
                SQWeakRef *w = _closure(ci->_closure)->_root;
                if(sq_type(w->_obj) != OT_NULL) {
                    TARGET = w->_obj;
                } else {
                    TARGET = _roottable; //shoud this be like this? or null
                }
                                }
                SQ_VM_NEXT(_OP_LOADROOT);
            SQ_VM_CASE(_OP_LOADBOOL) TARGET = arg1?true:false; SQ_VM_NEXT(_OP_LOADBOOL);
            SQ_VM_CASE(_OP_DMOVE) STK(arg0) = STK(arg1); STK(arg2) = STK(arg3); SQ_VM_NEXT(_OP_DMOVE);
            SQ_VM_CASE(_OP_JMP) {
                ci->_ip += (sarg1);
#ifdef SQ_ENABLE_JIT
                if(sarg1 < 0 && jit_enabled) {
                    SQJitProto *bj = _closure(ci->_closure)->_function->_jit;
                    if(bj && !bj->_entry && ((++bj->_loop_backedge_count) & 15) == 0) bj->_hot_count++;
                }
#endif
            } SQ_VM_NEXT(_OP_JMP);
            //case _OP_JNZ: if(!IsFalse(STK(arg0))) ci->_ip+=(sarg1); SQ_VM_NEXT(_OP_JMP);
            SQ_VM_CASE(_OP_JCMP)
#ifdef SQ_ENABLE_JIT
                if(jit_enabled) {
                    SQFunctionProto *jitfunc = _closure(ci->_closure)->_function;
                    SQInteger jit_ip = (SQInteger)((ci->_ip - jitfunc->_instructions) - 1);
                    SQJitProto *jit = jitfunc->_jit;
                    bool jit_error = false;
                    if((!jit || jit->MayEnterLoop(jit_ip)) &&
#if SQJIT_HAS_EXTERNAL_NATIVE
                        (!jit || force_osr || !SQJitProto::HasHeader(jit->_streaming_store_headers, jit_ip) ||
                            !SQJitProto::LongStoreRange(STK(arg2), STK(arg0))) &&
#endif
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
                        (!jit || force_osr || !SQJitProto::HasHeader(jit->_short_counted_headers, jit_ip) ||
                            !SQJitProto::ShortIntegerRange(STK(arg2), STK(arg0))) &&
#endif
                        sqjit_try_execute_current_loop(this, jit_ip, &jit_error)) {
                        SQ_VM_NEXT(_OP_JCMP);
                    }
                    if(jit_error) { SQ_THROW(); }
                }
#endif
                {
                    const SQObjectPtr &o1 = STK(arg2), &o2 = STK(arg0);
#ifdef SQ_ENABLE_JIT
                    if(SQJitFeedback *fb = SQ_JIT_FB_CUR()) sqjit_feedback_record_arith(fb, SQ_JIT_FB_IP(), o1, o2);
#endif
                    if((sq_type(o1) | sq_type(o2)) == OT_INTEGER) {
                        SQInteger i1 = _integer(o1), i2 = _integer(o2);
                        bool cond = false;
                        switch((CmpOP)arg3) {
                            case CMP_L:  cond = i1 < i2; break;
                            case CMP_LE: cond = i1 <= i2; break;
                            case CMP_G:  cond = i1 > i2; break;
                            case CMP_GE: cond = i1 >= i2; break;
                            default: goto jcmp_slow;
                        }
                        if(ISREFCOUNTED(sq_type(temp_reg))) temp_reg = cond;
                        if(!cond) ci->_ip += (sarg1);
                        SQ_VM_NEXT(_OP_JCMP);
                    }
                }
            jcmp_slow:
                _GUARD(CMP_OP((CmpOP)arg3,STK(arg2),STK(arg0),temp_reg));
                if(IsFalse(temp_reg)) ci->_ip+=(sarg1);
                SQ_VM_NEXT(_OP_JCMP);
            SQ_VM_CASE(_OP_JZ)
#ifdef SQ_ENABLE_JIT
                if(jit_enabled) {
                    SQFunctionProto *jitfunc = _closure(ci->_closure)->_function;
                    SQInteger jit_ip = (SQInteger)((ci->_ip - jitfunc->_instructions) - 1);
                    SQJitProto *jit = jitfunc->_jit;
                    bool jit_error = false;
                    if((!jit || jit->MayEnterLoop(jit_ip)) &&
                        sqjit_try_execute_current_loop(this, jit_ip, &jit_error)) {
                        SQ_VM_NEXT(_OP_JZ);
                    }
                    if(jit_error) { SQ_THROW(); }
                }
#endif
                {
                    SQObjectPtr &o = STK(arg0);
                    bool is_false = IsFalse(o);
                    if(is_false) ci->_ip += (sarg1);
                }
                SQ_VM_NEXT(_OP_JZ);
            SQ_VM_CASE(_OP_GETOUTER) {
                SQClosure *cur_cls = _closure(ci->_closure);
                SQOuter *otr = _outer(cur_cls->_outervalues[arg1]);
                TARGET = *(otr->_valptr);
                }
            SQ_VM_NEXT(_OP_GETOUTER);
            SQ_VM_CASE(_OP_SETOUTER) {
                SQClosure *cur_cls = _closure(ci->_closure);
                SQOuter   *otr = _outer(cur_cls->_outervalues[arg1]);
                *(otr->_valptr) = STK(arg2);
                if(arg0 != 0xFF) {
                    TARGET = STK(arg2);
                }
                }
            SQ_VM_NEXT(_OP_SETOUTER);
            SQ_VM_CASE(_OP_NEWOBJ)
                switch(arg3) {
                    case NOT_TABLE: TARGET = SQTable::Create(_ss(this), arg1); SQ_VM_NEXT(_OP_NEWOBJ);
                    case NOT_ARRAY: TARGET = SQArray::Create(_ss(this), 0); _array(TARGET)->Reserve(arg1); SQ_VM_NEXT(_OP_NEWOBJ);
                    case NOT_CLASS: { SQObjectPtr newcls; _GUARD(CLASS_OP(newcls,arg1,arg2)); TARGET = newcls; } SQ_VM_NEXT(_OP_NEWOBJ);
                    default: assert(0); SQ_VM_NEXT(_OP_NEWOBJ);
                }
            SQ_VM_CASE(_OP_APPENDARRAY)
                {
                    SQObject val;
                    val._unVal.raw = 0;
                switch(arg2) {
                case AAT_STACK:
                    val = STK(arg1); break;
                case AAT_LITERAL:
                    val = ci->_literals[arg1]; break;
                case AAT_INT:
                    val._type = OT_INTEGER;
#ifndef _SQ64
                    val._unVal.nInteger = (SQInteger)arg1;
#else
                    val._unVal.nInteger = (SQInteger)((SQInt32)arg1);
#endif
                    break;
                case AAT_FLOAT:
                    val._type = OT_FLOAT;
                    val._unVal.fFloat = *((const SQFloat *)&arg1);
                    break;
                case AAT_BOOL:
                    val._type = OT_BOOL;
                    val._unVal.nInteger = arg1;
                    break;
                default: val._type = OT_INTEGER; assert(0); break;

                }
                if(sq_type(STK(arg0)) != OT_ARRAY) {
                    Raise_Error(_SC("attempt to append to '%s'"), GetTypeName(STK(arg0)));
                    SQ_THROW();
                }
                _array(STK(arg0))->Append(val); SQ_VM_NEXT(_OP_APPENDARRAY);
                }
            SQ_VM_CASE(_OP_COMPARITH) {
                SQInteger selfidx = (((SQUnsignedInteger)arg1&0xFFFF0000)>>16);
                SQObjectPtr &self = STK(selfidx);
                SQObjectPtr &key = STK(arg2);
                SQObjectPtr &rhs = STK(arg1 & 0x0000FFFF);
                if(sq_type(self) == OT_ARRAY && sq_type(key) == OT_INTEGER && sq_type(rhs) == OT_INTEGER) {
                    SQArray *arr = _array(self);
                    SQInteger index = _integer(key);
                    if((SQUnsignedInteger)index < (SQUnsignedInteger)arr->Size() &&
                       sq_type(arr->_values[index]) == OT_INTEGER) {
                        SQInteger lhs = _integer(arr->_values[index]);
                        SQInteger r = _integer(rhs);
                        SQInteger res;
                        bool ok = true;
                        switch(arg3) {
                            case '+': res = (SQInteger)((SQUnsignedInteger)lhs + (SQUnsignedInteger)r); break;
                            case '-': res = (SQInteger)((SQUnsignedInteger)lhs - (SQUnsignedInteger)r); break;
                            case '*': res = (SQInteger)((SQUnsignedInteger)lhs * (SQUnsignedInteger)r); break;
                            default: ok = false; res = 0; break;
                        }
                        if(ok) {
                            arr->_values[index]._unVal.nInteger = res;
                            if(arg0 != 0xFF) TARGET = res;
                            SQ_VM_NEXT(_OP_COMPARITH);
                        }
                    }
                }
#ifdef SQ_ENABLE_JIT
                if(SQJitFeedback *fb = SQ_JIT_FB_CUR()) sqjit_feedback_record_member_set(fb, SQ_JIT_FB_IP(), self, key, rhs);
#endif
                _GUARD(DerefInc(arg3, TARGET, self, key, rhs, false, selfidx));
                }
                SQ_VM_NEXT(_OP_COMPARITH);
            SQ_VM_CASE(_OP_INC) {SQObjectPtr o(sarg3); _GUARD(DerefInc('+',TARGET, STK(arg1), STK(arg2), o, false, arg1));} SQ_VM_NEXT(_OP_INC);
            SQ_VM_CASE(_OP_INCL) {
                SQObjectPtr &a = STK(arg1);
                if(sq_type(a) == OT_INTEGER) {
                    a._unVal.nInteger = (SQInteger)((SQUnsignedInteger)_integer(a) + (SQUnsignedInteger)sarg3);
                }
                else {
                    SQObjectPtr o(sarg3); //_GUARD(LOCAL_INC('+',TARGET, STK(arg1), o));
                    _ARITH_(+,a,a,o);
                }
                           } SQ_VM_NEXT(_OP_INCL);
            SQ_VM_CASE(_OP_PINC) {SQObjectPtr o(sarg3); _GUARD(DerefInc('+',TARGET, STK(arg1), STK(arg2), o, true, arg1));} SQ_VM_NEXT(_OP_PINC);
            SQ_VM_CASE(_OP_PINCL) {
                SQObjectPtr &a = STK(arg1);
                if(sq_type(a) == OT_INTEGER) {
                    TARGET = a;
                    a._unVal.nInteger = (SQInteger)((SQUnsignedInteger)_integer(a) + (SQUnsignedInteger)sarg3);
                }
                else {
                    SQObjectPtr o(sarg3); _GUARD(PLOCAL_INC('+',TARGET, STK(arg1), o));
                }

                        } SQ_VM_NEXT(_OP_PINCL);
            SQ_VM_CASE(_OP_CMP) {
                const SQObjectPtr &o1 = STK(arg2), &o2 = STK(arg1);
#ifdef SQ_ENABLE_JIT
                if(SQJitFeedback *fb = SQ_JIT_FB_CUR()) sqjit_feedback_record_arith(fb, SQ_JIT_FB_IP(), o1, o2);
#endif
                if((sq_type(o1) | sq_type(o2)) == OT_INTEGER) {
                    SQInteger i1 = _integer(o1), i2 = _integer(o2);
                    switch((CmpOP)arg3) {
                        case CMP_L:  TARGET = (i1 < i2);  SQ_VM_NEXT(_OP_CMP);
                        case CMP_LE: TARGET = (i1 <= i2); SQ_VM_NEXT(_OP_CMP);
                        case CMP_G:  TARGET = (i1 > i2);  SQ_VM_NEXT(_OP_CMP);
                        case CMP_GE: TARGET = (i1 >= i2); SQ_VM_NEXT(_OP_CMP);
                        default: break;
                    }
                }
                _GUARD(CMP_OP((CmpOP)arg3, o1, o2, TARGET));
            } SQ_VM_NEXT(_OP_CMP);
            SQ_VM_CASE(_OP_EXISTS) {
                // Membership is raw even on a delegated table. Preserve the
                // scratch reference on hits and leave it unchanged on misses.
                if(sq_type(STK(arg1)) == OT_TABLE) {
                    const auto *slot = _table(STK(arg1))->GetRawSlot(STK(arg2));
                    if(slot) temp_reg = _realval(*slot);
                    TARGET = slot != NULL;
                } else {
                    TARGET = Get(STK(arg1), STK(arg2), temp_reg,
                        GET_FLAG_DO_NOT_RAISE_ERROR | GET_FLAG_RAW, DONT_FALL_BACK);
                }
                SQ_VM_NEXT(_OP_EXISTS);
            }
            SQ_VM_CASE(_OP_INSTANCEOF)
                if(sq_type(STK(arg1)) != OT_CLASS)
                {Raise_Error(_SC("cannot apply instanceof between a %s and a %s"),GetTypeName(STK(arg1)),GetTypeName(STK(arg2))); SQ_THROW();}
                TARGET = (sq_type(STK(arg2)) == OT_INSTANCE) ? (_instance(STK(arg2))->InstanceOf(_class(STK(arg1)))?true:false) : false;
                SQ_VM_NEXT(_OP_INSTANCEOF);
            SQ_VM_CASE(_OP_AND) {
                SQObjectPtr &o = STK(arg2);
                bool is_false = IsFalse(o);
                if(is_false) {
                    TARGET = o;
                    ci->_ip += (sarg1);
                }
            } SQ_VM_NEXT(_OP_AND);
            SQ_VM_CASE(_OP_OR) {
                SQObjectPtr &o = STK(arg2);
                bool is_false = IsFalse(o);
                if(!is_false) {
                    TARGET = o;
                    ci->_ip += (sarg1);
                }
            } SQ_VM_NEXT(_OP_OR);
            SQ_VM_CASE(_OP_NEG) _GUARD(NEG_OP(TARGET,STK(arg1))); SQ_VM_NEXT(_OP_NEG);
            SQ_VM_CASE(_OP_NOT) {
                SQObjectPtr &o = STK(arg1);
                TARGET = IsFalse(o);
            } SQ_VM_NEXT(_OP_NOT);
            SQ_VM_CASE(_OP_BWNOT)
                if(sq_type(STK(arg1)) == OT_INTEGER) {
                    SQInteger t = _integer(STK(arg1));
                    TARGET = SQInteger(~t);
                    SQ_VM_NEXT(_OP_BWNOT);
                }
                Raise_Error(_SC("attempt to perform a bitwise op on a %s"), GetTypeName(STK(arg1)));
                SQ_THROW();
            SQ_VM_CASE(_OP_CLOSURE) {
                SQClosure *c = ci->_closure._unVal.pClosure;
                SQFunctionProto *fp = c->_function;
                if(!CLOSURE_OP(TARGET,fp->_functions[arg1]._unVal.pFunctionProto,arg2)) { SQ_THROW(); }
                SQ_VM_NEXT(_OP_CLOSURE);
            }
            SQ_VM_CASE(_OP_YIELD){
                if(ci->_generator) {
                    if(sarg1 != MAX_FUNC_STACKSIZE) temp_reg = STK(arg1);
					if (_openouters) CloseOuters(Registers());
                    _GUARD(ci->_generator->Yield(this,arg2));
					traps -= ci->_etraps;
                    if(sarg1 != MAX_FUNC_STACKSIZE) _Swap(STK(arg1),temp_reg);//STK(arg1) = temp_reg;
                }
                else { Raise_Error(_SC("trying to yield a '%s',only genenerator can be yielded"), GetTypeName(ci->_closure)); SQ_THROW();}
                if(Return(arg0, arg1, temp_reg)){
                    assert(traps == 0);
                    outres = temp_reg;
                    return true;
                }

                }
                SQ_VM_NEXT(_OP_YIELD);
            SQ_VM_CASE(_OP_RESUME)
                if(sq_type(STK(arg1)) != OT_GENERATOR){ Raise_Error(_SC("trying to resume a '%s',only genenerator can be resumed"), GetTypeName(STK(arg1))); SQ_THROW();}
                _GUARD(_generator(STK(arg1))->Resume(this, TARGET));
                traps += ci->_etraps;
                SQ_VM_NEXT(_OP_RESUME);
            SQ_VM_CASE(_OP_FOREACH){ int tojump;
                if(arg0 == 1 && arg2 == 2 && sq_type(STK(1)) == OT_STRING &&
                   (sq_type(STK(4)) == OT_NULL ||
                    (sq_type(STK(4)) == OT_INTEGER && _integer(STK(4)) == 1)) &&
                   !_debughook &&
                   SQByteScan::TryLoop(this, _closure(ci->_closure), tojump)) {
                    ci->_ip += tojump;
                    SQ_VM_NEXT(_OP_FOREACH);
                }
                if(sarg1 >= 19 && sq_type(STK(arg0)) == OT_STRING &&
                   sq_type(STK(arg2+2)) == OT_NULL && !_debughook &&
#ifdef SQ_ENABLE_JIT
                   !SQ_JIT_FB_CUR() &&
#endif
                   SQByteScan::TryIntegerFold(this, _closure(ci->_closure))) {
#ifdef SQ_ENABLE_JIT
                    if(jit_enabled && _sharedstate->_jit_context->collect_stats)
                        _sharedstate->_jit_context->Diagnostics().total.integer_fold_bytes += _string(STK(arg0))->_len;
#endif
                    ci->_ip += sarg1;
                    SQ_VM_NEXT(_OP_FOREACH);
                }
                CallInfo *prev_ci = ci;
                _GUARD(FOREACH_OP(STK(arg0),STK(arg2),STK(arg2+1),STK(arg2+2),arg2,sarg1,tojump));
                if(ci != prev_ci) traps += ci->_etraps;
                ci->_ip += tojump; }
                SQ_VM_NEXT(_OP_FOREACH);
            SQ_VM_CASE(_OP_POSTFOREACH)
                if(sq_type(STK(arg0)) != OT_GENERATOR) {
                    Raise_Error(_SC("invalid generator in foreach"));
                    SQ_THROW();
                }
                if(_generator(STK(arg0))->_state == SQGenerator::eDead)
                    ci->_ip += (sarg1 - 1);
                SQ_VM_NEXT(_OP_POSTFOREACH);
            SQ_VM_CASE(_OP_CLONE) _GUARD(Clone(STK(arg1), TARGET)); SQ_VM_NEXT(_OP_CLONE);
            SQ_VM_CASE(_OP_TYPEOF) _GUARD(TypeOf(STK(arg1), TARGET)) SQ_VM_NEXT(_OP_TYPEOF);
            SQ_VM_CASE(_OP_PUSHTRAP){
                SQInstruction *_iv = _closure(ci->_closure)->_function->_instructions;
                _etraps.push_back(SQExceptionTrap(_top,_stackbase, &_iv[(ci->_ip-_iv)+arg1], arg0)); traps++;
                ci->_etraps++;
                              }
                SQ_VM_NEXT(_OP_PUSHTRAP);
            SQ_VM_CASE(_OP_POPTRAP) {
                for(SQInteger i = 0; i < arg0; i++) {
                    _etraps.pop_back(); traps--;
                    ci->_etraps--;
                }
                              }
                SQ_VM_NEXT(_OP_POPTRAP);
            SQ_VM_CASE(_OP_THROW) Raise_Error(TARGET); SQ_THROW(); SQ_VM_NEXT(_OP_THROW);
            SQ_VM_CASE(_OP_NEWSLOTA)
                _GUARD(NewSlotA(STK(arg1),STK(arg2),STK(arg3),(arg0&NEW_SLOT_ATTRIBUTES_FLAG) ? STK(arg2-1) : SQObjectPtr(),(arg0&NEW_SLOT_STATIC_FLAG)?true:false,false));
                SQ_VM_NEXT(_OP_NEWSLOTA);
            SQ_VM_CASE(_OP_GETBASE){
                SQClosure *clo = _closure(ci->_closure);
                if(clo->_base) {
                    TARGET = clo->_base;
                }
                else {
                    TARGET.Null();
                }
                SQ_VM_NEXT(_OP_GETBASE);
            }
            SQ_VM_CASE(_OP_CLOSE)
                if(_openouters) CloseOuters(&(STK(arg1)));
                SQ_VM_NEXT(_OP_CLOSE);
            default: ci->_ip = instruction + 1;
            }

        }
    }
#ifdef SQ_VM_THREADED
// Each tail is a distinct dispatch site. This keeps the previous opcode in
// branch-predictor history without bypassing any instruction-local destructor.
#define SQ_VM_DISPATCH_TAIL(opcode) \
    sq_next_##opcode: \
        instruction = ci->_ip; \
    sq_local_##opcode: \
        if(instruction->op > _OP_CLOSE) { ci->_ip = instruction + 1; goto exception_restore; } \
        goto *dispatch[instruction->op];
    SQ_VM_OPS(SQ_VM_DISPATCH_TAIL)
#undef SQ_VM_DISPATCH_TAIL
#endif
#undef _i_
#undef SQ_VM_LOCAL_NEXT
#undef SQ_VM_LOCAL
#undef SQ_VM_CASE
exception_trap:
    {
        SQObjectPtr currerror = _lasterror;
//      dumpstack(_stackbase);
//      SQInteger n = 0;
        SQInteger last_top = _top;

        if(_ss(this)->_notifyallexceptions || (!traps && raiseerror)) CallErrorHandler(currerror);

        while( ci ) {
            if(ci->_etraps > 0) {
                SQExceptionTrap &et = _etraps.top();
                // The catch register reuses the first local in the try scope.
                // Preserve escaped closures before that register and the rest
                // of the unwound scope are reused by the exception handler.
                if(_openouters) CloseOuters(&_stack._vals[et._stackbase + et._extarget]);
                ci->_ip = et._ip;
                _top = et._stacksize;
                SetStackBase(et._stackbase);
                STK(et._extarget) = currerror;
                _etraps.pop_back(); traps--; ci->_etraps--;
                while(last_top >= _top) _stack._vals[last_top--].Null();
                goto exception_restore;
            }
            else if (_debughook) {
                    //notify debugger of a "return"
                    //even if it really an exception unwinding the stack
                    for(SQInteger i = 0; i < ci->_ncalls; i++) {
                        CallDebugHook(_SC('r'));
                    }
            }
            if(ci->_generator) ci->_generator->Kill();
            bool mustbreak = ci && ci->_root;
            LeaveFrame();
            if(mustbreak) break;
        }

        _lasterror = currerror;
        return false;
    }
    assert(0);
}

bool SQVM::CreateClassInstance(SQClass *theclass, SQObjectPtr &inst, SQObjectPtr &constructor)
{
    inst = theclass->CreateInstance();
    if(!theclass->GetConstructor(constructor)) {
        constructor.Null();
    }
    return true;
}

void SQVM::CallErrorHandler(SQObjectPtr &error)
{
    if(sq_type(_errorhandler) != OT_NULL) {
        SQObjectPtr out;
        Push(_roottable); Push(error);
        Call(_errorhandler, 2, _top-2, out,SQFalse);
        Pop(2);
    }
}


void SQVM::CallDebugHook(SQInteger type,SQInteger forcedline)
{
    _debughook = false;
    SQFunctionProto *func=_closure(ci->_closure)->_function;
    if(_debughook_native) {
        const SQChar *src = sq_type(func->_sourcename) == OT_STRING?_stringval(func->_sourcename):NULL;
        const SQChar *fname = sq_type(func->_name) == OT_STRING?_stringval(func->_name):NULL;
        SQInteger line = forcedline?forcedline:func->GetLine(ci->_ip);
        _debughook_native(this,type,src,line,fname);
    }
    else {
        SQObjectPtr temp_reg;
        SQInteger nparams=5;
        Push(_roottable); Push(type); Push(func->_sourcename); Push(forcedline?forcedline:func->GetLine(ci->_ip)); Push(func->_name);
        Call(_debughook_closure,nparams,_top-nparams,temp_reg,SQFalse);
        Pop(nparams);
    }
    _debughook = true;
}

bool SQVM::CallNative(SQNativeClosure *nclosure, SQInteger nargs, SQInteger newbase, SQObjectPtr &retval, SQInt32 target,bool &suspend, bool &tailcall)
{
    SQInteger nparamscheck = nclosure->_nparamscheck;
    SQInteger newtop = newbase + nargs + nclosure->_noutervalues;

    if (_nnativecalls + 1 > MAX_NATIVE_CALLS) {
        Raise_Error(_SC("Native stack overflow"));
        return false;
    }

    if(nparamscheck && (((nparamscheck > 0) && (nparamscheck != nargs)) ||
        ((nparamscheck < 0) && (nargs < (-nparamscheck)))))
    {
        Raise_Error(_SC("wrong number of parameters"));
        return false;
    }

    SQInteger tcs;
    SQIntVec &tc = nclosure->_typecheck;
    if((tcs = tc.size())) {
        for(SQInteger i = 0; i < nargs && i < tcs; i++) {
            const SQObjectPtr &arg = (i == 0 && nclosure->_env) ? nclosure->_env->_obj : _stack._vals[newbase+i];
            if((tc._vals[i] != -1) && !(sq_type(arg) & tc._vals[i])) {
                Raise_ParamTypeError(i,tc._vals[i], sq_type(arg));
                return false;
            }
        }
    }

    if(nclosure->_builtin == SQBuiltin::IntegerGetter && nargs == 1 && !_debughook && !nclosure->_env &&
       newbase < _top && newtop + MIN_STACK_OVERHEAD <= (SQInteger)_stack.size() &&
       (!_openouters || _openouters->_valptr < _stack._vals + newbase)) {
        // Mirror the capture and result left in live caller registers.
        // Let the full frame perform any potentially observable releases.
        SQObjectPtr *stack = _stack._vals;
        const SQObjectPtr &capture = nclosure->OuterValues()[0];
        SQObjectPtr &slot = stack[newtop - 1];
        const bool same = ISREFCOUNTED(sq_type(slot)) && sq_type(slot) == sq_type(capture) &&
                          _refcounted(slot) == _refcounted(capture);
        if((!ISREFCOUNTED(sq_type(slot)) || same) &&
           !ISREFCOUNTED(sq_type(stack[newtop])) &&
           (newtop + 1 < _top || sq_type(stack[newtop + 1]) == OT_NULL)) {
            if(newtop - 1 >= _top) slot.Null();
            else if(!same) slot = capture;
            SQInteger value = nclosure->ReadInteger();
            if(newtop < _top) stack[newtop] = value;
            else stack[newtop].Null();
            suspend = tailcall = false;
            retval = value;
            return true;
        }
    }

    // These registered callbacks cannot touch the VM or return objects. The
    // caller's stack roots the arguments and closure throughout execution.
    // Retain ordinary frames for debugger visibility and bound environments.
    if(nclosure->_leaf && !_debughook && !nclosure->_env) {
        SQObject result; result._type = OT_NULL; result._unVal.raw = 0;
        const SQChar *error = NULL;
        SQRESULT status = nclosure->_leaf(nclosure->_leaf_context,
            static_cast<const SQObject*>(&_stack._vals[newbase]), nargs, sizeof(SQObjectPtr), &result, &error);
        suspend = false;
        tailcall = false;
        if(SQ_FAILED(status)) {
            Raise_Error(_SC("%s"), error ? error : _SC("native leaf failed"));
            return false;
        }
        if(result._type != OT_NULL && result._type != OT_INTEGER &&
           result._type != OT_FLOAT && result._type != OT_BOOL) {
            Raise_Error(_SC("native leaf returned a non-scalar value"));
            return false;
        }
        if(result._type == OT_NULL) result._unVal.raw = 0;
        else if(result._type == OT_BOOL) result._unVal.nInteger = result._unVal.nInteger ? 1 : 0;
        retval = result;
        return true;
    }

    if(!EnterFrame(newbase, newtop, false)) return false;
    ci->_closure  = nclosure;
	ci->_target = target;

    SQInteger outers = nclosure->_noutervalues;
    for (SQInteger i = 0; i < outers; i++) {
        _stack._vals[newbase+nargs+i] = nclosure->OuterValues()[i];
    }
    if(nclosure->_env) {
        _stack._vals[newbase] = nclosure->_env->_obj;
    }

    _nnativecalls++;
    SQInteger ret = (nclosure->_function)(this);
    _nnativecalls--;

    suspend = false;
	tailcall = false;
	if (ret == SQ_TAILCALL_FLAG) {
		tailcall = true;
		return true;
	}
    else if (ret == SQ_SUSPEND_FLAG) {
        suspend = true;
    }
    else if (ret < 0) {
        LeaveFrame();
        Raise_Error(_lasterror);
        return false;
    }
    if(ret) {
        retval = _stack._vals[_top-1];
    }
    else {
        retval.Null();
    }
    //retval = ret ? _stack._vals[_top-1] : _null_;
    LeaveFrame();
    return true;
}

bool SQVM::TailCall(SQClosure *closure, SQInteger parambase,SQInteger nparams)
{
	SQInteger last_top = _top;
	SQObjectPtr clo = closure;
	if (ci->_root)
	{
		Raise_Error("root calls cannot invoke tailcalls");
		return false;
	}
	for (SQInteger i = 0; i < nparams; i++) STK(i) = STK(parambase + i);
	bool ret = StartCall(closure, ci->_target, nparams, _stackbase, true);
	if (last_top >= _top) {
		_top = last_top;
	}
	return ret;
}

#define FALLBACK_OK         0
#define FALLBACK_NO_MATCH   1
#define FALLBACK_ERROR      2

bool SQVM::Get(const SQObjectPtr &self, const SQObjectPtr &key, SQObjectPtr &dest, SQUnsignedInteger getflags, SQInteger selfidx)
{
    switch(sq_type(self)){
    case OT_TABLE:
        if(_table(self)->Get(key,dest))return true;
        break;
    case OT_ARRAY:
        if (sq_isnumeric(key)) { if (_array(self)->Get(tointeger(key), dest)) { return true; } if ((getflags & GET_FLAG_DO_NOT_RAISE_ERROR) == 0) Raise_IdxError(key); return false; }
        break;
    case OT_INSTANCE:
        if(_instance(self)->Get(key,dest)) return true;
        break;
    case OT_CLASS:
        if(_class(self)->Get(key,dest)) return true;
        break;
    case OT_STRING:
        if(sq_isnumeric(key)){
            SQInteger n = tointeger(key);
            SQInteger len = _string(self)->_len;
            if (n < 0) { n += len; }
            if (n >= 0 && n < len) {
                dest = SQInteger((unsigned char)_stringval(self)[n]);
                return true;
            }
            if ((getflags & GET_FLAG_DO_NOT_RAISE_ERROR) == 0) Raise_IdxError(key);
            return false;
        }
        break;
    default:break; //shut up compiler
    }
    if ((getflags & GET_FLAG_RAW) == 0) {
        switch(FallBackGet(self,key,dest)) {
            case FALLBACK_OK: return true; //okie
            case FALLBACK_NO_MATCH: break; //keep falling back
            case FALLBACK_ERROR: return false; // the metamethod failed
        }
        if(InvokeDefaultDelegate(self,key,dest)) {
            return true;
        }
    }
//#ifdef ROOT_FALLBACK
    if(selfidx == 0) {
        SQWeakRef *w = _closure(ci->_closure)->_root;
        if(sq_type(w->_obj) != OT_NULL)
        {
            if(Get(*((const SQObjectPtr *)&w->_obj),key,dest,0,DONT_FALL_BACK)) return true;
        }

    }
//#endif
    if ((getflags & GET_FLAG_DO_NOT_RAISE_ERROR) == 0) Raise_IdxError(key);
    return false;
}

bool SQVM::InvokeDefaultDelegate(const SQObjectPtr &self,const SQObjectPtr &key,SQObjectPtr &dest)
{
    SQTable *ddel = NULL;
    switch(sq_type(self)) {
        case OT_CLASS: ddel = _class_ddel; break;
        case OT_TABLE: ddel = _table_ddel; break;
        case OT_ARRAY: ddel = _array_ddel; break;
        case OT_STRING: ddel = _string_ddel; break;
        case OT_INSTANCE: ddel = _instance_ddel; break;
        case OT_INTEGER:case OT_FLOAT:case OT_BOOL: ddel = _number_ddel; break;
        case OT_GENERATOR: ddel = _generator_ddel; break;
        case OT_CLOSURE: case OT_NATIVECLOSURE: ddel = _closure_ddel; break;
        case OT_THREAD: ddel = _thread_ddel; break;
        case OT_WEAKREF: ddel = _weakref_ddel; break;
        default: return false;
    }
    return  ddel->Get(key,dest);
}


SQInteger SQVM::FallBackGet(const SQObjectPtr &self,const SQObjectPtr &key,SQObjectPtr &dest)
{
    switch(sq_type(self)){
    case OT_TABLE:
    case OT_USERDATA:
        //delegation
        if(_delegable(self)->_delegate) {
            if(Get(SQObjectPtr(_delegable(self)->_delegate),key,dest, GET_FLAG_DO_NOT_RAISE_ERROR,DONT_FALL_BACK)) return FALLBACK_OK;
        }
        else {
            return FALLBACK_NO_MATCH;
        }
        //go through
    case OT_INSTANCE: {
        SQObjectPtr closure;
        if(sq_type(self) == OT_INSTANCE && sq_type(key) == OT_STRING && _instance(self)->_class->MtGetIgnoresString()) {
            return FALLBACK_NO_MATCH;
        }
        if(_delegable(self)->GetMetaMethod(this, MT_GET, closure)) {
#ifdef SQ_ENABLE_JIT
            if(sq_type(closure) == OT_CLOSURE) {
                SQClosure *jitclosure = _closure(closure);
                SQFunctionProto *jitproto = jitclosure->_function;
                if(jitproto && jitproto->_jit && jitproto->_jit->_entry) {
                    SQObjectPtr args[2] = {self, key};
                    if(sqjit_try_execute_closure(this, jitclosure, args, 2, dest)) {
                        return FALLBACK_OK;
                    }
                }
            }
#endif
            Push(self);Push(key);
            _nmetamethodscall++;
            AutoDec ad(&_nmetamethodscall);
            if(Call(closure, 2, _top - 2, dest, SQFalse)) {
                Pop(2);
                return FALLBACK_OK;
            }
            else {
                Pop(2);
                if(sq_type(_lasterror) != OT_NULL) { //NULL means "clean failure" (not found)
                    return FALLBACK_ERROR;
                }
            }
        }
                      }
        break;
    default: break;//shutup GCC 4.x
    }
    // no metamethod or no fallback type
    return FALLBACK_NO_MATCH;
}

bool SQVM::Set(const SQObjectPtr &self,const SQObjectPtr &key,const SQObjectPtr &val,SQInteger selfidx)
{
    switch(sq_type(self)){
    case OT_TABLE:
        if(_table(self)->Set(key,val)) return true;
        break;
    case OT_INSTANCE:
        if(_instance(self)->Set(key,val)) return true;
        break;
    case OT_ARRAY:
        if(!sq_isnumeric(key)) { Raise_Error(_SC("indexing %s with %s"),GetTypeName(self),GetTypeName(key)); return false; }
        if(!_array(self)->Set(tointeger(key),val)) {
            Raise_IdxError(key);
            return false;
        }
        return true;
  	case OT_USERDATA: break; // must fall back
    default:
        Raise_Error(_SC("trying to set '%s'"),GetTypeName(self));
        return false;
    }

    switch(FallBackSet(self,key,val)) {
        case FALLBACK_OK: return true; //okie
        case FALLBACK_NO_MATCH: break; //keep falling back
        case FALLBACK_ERROR: return false; // the metamethod failed
    }
    if(selfidx == 0) {
        if(_table(_roottable)->Set(key,val))
            return true;
    }
    Raise_IdxError(key);
    return false;
}

SQInteger SQVM::FallBackSet(const SQObjectPtr &self,const SQObjectPtr &key,const SQObjectPtr &val)
{
    switch(sq_type(self)) {
    case OT_TABLE:
        if(_table(self)->_delegate) {
            if(Set(_table(self)->_delegate,key,val,DONT_FALL_BACK)) return FALLBACK_OK;
        }
        //keps on going
    case OT_INSTANCE:
    case OT_USERDATA:{
        SQObjectPtr closure;
        SQObjectPtr t;
        if(_delegable(self)->GetMetaMethod(this, MT_SET, closure)) {
#ifdef SQ_ENABLE_JIT
            if(sq_type(closure) == OT_CLOSURE) {
                SQClosure *jitclosure = _closure(closure);
                SQFunctionProto *jitproto = jitclosure->_function;
                if(jitproto && jitproto->_jit && jitproto->_jit->_entry) {
                    SQObjectPtr args[3] = {self, key, val};
                    if(sqjit_try_execute_closure(this, jitclosure, args, 3, t)) {
                        return FALLBACK_OK;
                    }
                }
            }
#endif
            Push(self);Push(key);Push(val);
            _nmetamethodscall++;
            AutoDec ad(&_nmetamethodscall);
            if(Call(closure, 3, _top - 3, t, SQFalse)) {
                Pop(3);
                return FALLBACK_OK;
            }
            else {
                Pop(3);
                if(sq_type(_lasterror) != OT_NULL) { //NULL means "clean failure" (not found)
                    return FALLBACK_ERROR;
                }
            }
        }
                     }
        break;
        default: break;//shutup GCC 4.x
    }
    // no metamethod or no fallback type
    return FALLBACK_NO_MATCH;
}

bool SQVM::Clone(const SQObjectPtr &self,SQObjectPtr &target)
{
    SQObjectPtr temp_reg;
    SQObjectPtr newobj;
    switch(sq_type(self)){
    case OT_TABLE:
        newobj = _table(self)->Clone();
        goto cloned_mt;
    case OT_INSTANCE: {
        newobj = _instance(self)->Clone(_ss(this));
cloned_mt:
        SQObjectPtr closure;
        if(_delegable(newobj)->_delegate && _delegable(newobj)->GetMetaMethod(this,MT_CLONED,closure)) {
            Push(newobj);
            Push(self);
            if(!CallMetaMethod(closure,MT_CLONED,2,temp_reg))
                return false;
        }
        }
        target = newobj;
        return true;
    case OT_ARRAY:
        target = _array(self)->Clone();
        return true;
    default:
        Raise_Error(_SC("cloning a %s"), GetTypeName(self));
        return false;
    }
}

bool SQVM::NewSlotA(const SQObjectPtr &self,const SQObjectPtr &key,const SQObjectPtr &val,const SQObjectPtr &attrs,bool bstatic,bool raw)
{
    if(sq_type(self) != OT_CLASS) {
        Raise_Error(_SC("object must be a class"));
        return false;
    }
    SQClass *c = _class(self);
    if(!raw) {
        SQObjectPtr &mm = c->_metamethods[MT_NEWMEMBER];
        if(sq_type(mm) != OT_NULL ) {
            Push(self); Push(key); Push(val);
            Push(attrs);
            Push(bstatic);
            return CallMetaMethod(mm,MT_NEWMEMBER,5,temp_reg);
        }
    }
    if(!NewSlot(self, key, val,bstatic))
        return false;
    if(sq_type(attrs) != OT_NULL) {
        c->SetAttributes(key,attrs);
    }
    return true;
}

bool SQVM::NewSlot(const SQObjectPtr &self,const SQObjectPtr &key,const SQObjectPtr &val,bool bstatic)
{
    if(sq_type(key) == OT_NULL) { Raise_Error(_SC("null cannot be used as index")); return false; }
    switch(sq_type(self)) {
    case OT_TABLE: {
        bool rawcall = true;
        if(_table(self)->_delegate) {
            SQObjectPtr res;
            if(!_table(self)->Get(key,res)) {
                SQObjectPtr closure;
                if(_delegable(self)->_delegate && _delegable(self)->GetMetaMethod(this,MT_NEWSLOT,closure)) {
                    Push(self);Push(key);Push(val);
                    if(!CallMetaMethod(closure,MT_NEWSLOT,3,res)) {
                        return false;
                    }
                    rawcall = false;
                }
                else {
                    rawcall = true;
                }
            }
        }
        if(rawcall) _table(self)->NewSlot(key,val); //cannot fail

        break;}
    case OT_INSTANCE: {
        SQObjectPtr res;
        SQObjectPtr closure;
        if(_delegable(self)->_delegate && _delegable(self)->GetMetaMethod(this,MT_NEWSLOT,closure)) {
            Push(self);Push(key);Push(val);
            if(!CallMetaMethod(closure,MT_NEWSLOT,3,res)) {
                return false;
            }
            break;
        }
        Raise_Error(_SC("class instances do not support the new slot operator"));
        return false;
        break;}
    case OT_CLASS:
        if(!_class(self)->NewSlot(_ss(this),key,val,bstatic)) {
            if(_class(self)->_locked) {
                Raise_Error(_SC("trying to modify a class that has already been instantiated"));
                return false;
            }
            else {
                SQObjectPtr oval = PrintObjVal(key);
                Raise_Error(_SC("the property '%s' already exists"),_stringval(oval));
                return false;
            }
        }
        break;
    default:
        Raise_Error(_SC("indexing %s with %s"),GetTypeName(self),GetTypeName(key));
        return false;
        break;
    }
    return true;
}



bool SQVM::DeleteSlot(const SQObjectPtr &self,const SQObjectPtr &key,SQObjectPtr &res)
{
    switch(sq_type(self)) {
    case OT_TABLE:
    case OT_INSTANCE:
    case OT_USERDATA: {
        SQObjectPtr t;
        //bool handled = false;
        SQObjectPtr closure;
        if(_delegable(self)->_delegate && _delegable(self)->GetMetaMethod(this,MT_DELSLOT,closure)) {
            Push(self);Push(key);
            return CallMetaMethod(closure,MT_DELSLOT,2,res);
        }
        else {
            if(sq_type(self) == OT_TABLE) {
                if(_table(self)->Get(key,t)) {
                    _table(self)->Remove(key);
                }
                else {
                    Raise_IdxError((const SQObject &)key);
                    return false;
                }
            }
            else {
                Raise_Error(_SC("cannot delete a slot from %s"),GetTypeName(self));
                return false;
            }
        }
        res = t;
                }
        break;
    default:
        Raise_Error(_SC("attempt to delete a slot from a %s"),GetTypeName(self));
        return false;
    }
    return true;
}

bool SQVM::Call(SQObjectPtr &closure,SQInteger nparams,SQInteger stackbase,SQObjectPtr &outres,SQBool raiseerror)
{
#ifdef _DEBUG
SQInteger prevstackbase = _stackbase;
#endif
    switch(sq_type(closure)) {
    case OT_CLOSURE:
#ifdef SQ_ENABLE_JIT
        // Metamethods and embedding API calls reach Call rather than _OP_CALL.
        // Reuse the same guarded entry before allocating an interpreter frame.
        if(!_closure(closure)->_env && stackbase >= 0 && stackbase <= _top &&
            nparams >= 0 && nparams <= _top - stackbase) {
            SQFunctionProto *proto = _closure(closure)->_function;
            if(proto->_jit && proto->_jit->_entry &&
                sqjit_try_execute_closure(this, _closure(closure),
                    &_stack._vals[stackbase], nparams, outres)) return true;
        }
#endif
        return Execute(closure, nparams, stackbase, outres, raiseerror);
        break;
    case OT_NATIVECLOSURE:{
        bool dummy;
        return CallNative(_nativeclosure(closure), nparams, stackbase, outres, -1, dummy, dummy);

                          }
        break;
    case OT_CLASS: {
        SQObjectPtr constr;
        SQObjectPtr temp;
        CreateClassInstance(_class(closure),outres,constr);
        SQObjectType ctype = sq_type(constr);
        if (ctype == OT_NATIVECLOSURE || ctype == OT_CLOSURE) {
            _stack[stackbase] = outres;
            return Call(constr,nparams,stackbase,temp,raiseerror);
        }
        return true;
                   }
        break;
    default:
        Raise_Error(_SC("attempt to call '%s'"), GetTypeName(closure));
        return false;
    }
#ifdef _DEBUG
    if(!_suspended) {
        assert(_stackbase == prevstackbase);
    }
#endif
    return true;
}

bool SQVM::CallMetaMethod(SQObjectPtr &closure,SQMetaMethod SQ_UNUSED_ARG(mm),SQInteger nparams,SQObjectPtr &outres)
{
    //SQObjectPtr closure;

    _nmetamethodscall++;
#ifdef SQ_ENABLE_JIT
    if(sq_type(closure) == OT_CLOSURE) {
        SQClosure *jitclosure = _closure(closure);
        SQFunctionProto *jitproto = jitclosure->_function;
        if(jitproto && jitproto->_jit && jitproto->_jit->_entry) {
            if(sqjit_try_execute_closure(this, jitclosure,
                &_stack._vals[_top - nparams], nparams, outres)) {
                _nmetamethodscall--;
                Pop(nparams);
                return true;
            }
        }
    }
#endif
    if(Call(closure, nparams, _top - nparams, outres, SQFalse)) {
        _nmetamethodscall--;
        Pop(nparams);
        return true;
    }
    _nmetamethodscall--;
    //}
    Pop(nparams);
    return false;
}

void SQVM::FindOuter(SQObjectPtr &target, SQObjectPtr *stackindex)
{
    SQOuter **pp = &_openouters;
    SQOuter *p;
    SQOuter *otr;

    while ((p = *pp) != NULL && p->_valptr >= stackindex) {
        if (p->_valptr == stackindex) {
            target = SQObjectPtr(p);
            return;
        }
        pp = &p->_next;
    }
    otr = SQOuter::Create(_ss(this), stackindex);
    otr->_next = *pp;
    otr->_idx  = (stackindex - _stack._vals);
    __ObjAddRef(otr);
    *pp = otr;
    target = SQObjectPtr(otr);
}

bool SQVM::EnterFrame(SQInteger newbase, SQInteger newtop, bool tailcall)
{
    if( !tailcall ) {
        if( _callsstacksize == _alloccallsstacksize ) {
            GrowCallStack();
        }
        ci = &_callsstack[_callsstacksize++];
        ci->_prevstkbase = (SQInt32)(newbase - _stackbase);
        ci->_prevtop = (SQInt32)(_top - _stackbase);
        ci->_etraps = 0;
        ci->_ncalls = 1;
        ci->_generator = NULL;
        ci->_root = SQFalse;
    }
    else {
        ci->_ncalls++;
    }

    SetStackBase(newbase);
    _top = newtop;
    if(newtop + MIN_STACK_OVERHEAD > (SQInteger)_stack.size()) {
        if(_nmetamethodscall) {
            Raise_Error(_SC("stack overflow, cannot resize stack while in a metamethod"));
            return false;
        }
        ResizeStack(newtop + (MIN_STACK_OVERHEAD << 2));
    }
    return true;
}

void SQVM::LeaveFrame() {
    SQInteger last_top = _top;
    SQInteger last_stackbase = _stackbase;
    SQInteger css = --_callsstacksize;

    /* First clean out the call stack frame */
    ci->_closure.Null();
    SetStackBase(_stackbase - ci->_prevstkbase);
    _top = _stackbase + ci->_prevtop;
    ci = (css) ? &_callsstack[css-1] : NULL;

    if(_openouters) CloseOuters(&(_stack._vals[last_stackbase]));
    while (last_top >= _top) {
        _stack._vals[last_top--].Null();
    }
}

void SQVM::ResizeStack(SQInteger slots)
{
    _stack.resize(slots);
    _registers = _stack._vals + _stackbase;
    SQOuter *p = _openouters;
    while (p) {
        p->_valptr = _stack._vals + p->_idx;
        p = p->_next;
    }
}

void SQVM::CloseOuters(SQObjectPtr *stackindex) {
  SQOuter *p;
  while ((p = _openouters) != NULL && p->_valptr >= stackindex) {
    p->_value = *(p->_valptr);
    p->_valptr = &p->_value;
    _openouters = p->_next;
    __ObjRelease(p);
  }
}

void SQVM::Remove(SQInteger n) {
    n = (n >= 0)?n + _stackbase - 1:_top + n;
    if(n < _stackbase || n >= _top) return;
    for(SQInteger i = n; i < _top - 1; i++){
        _stack[i] = _stack[i+1];
    }
    _stack[_top - 1].Null();
    _top--;
}

void SQVM::Pop() {
    _stack[--_top].Null();
}

void SQVM::Pop(SQInteger n) {
    for(SQInteger i = 0; i < n; i++){
        _stack[--_top].Null();
    }
}

void SQVM::PushNull() {
    if(_top >= (SQInteger)_stack.size()) ResizeStack(_top + MIN_STACK_OVERHEAD);
    _stack[_top++].Null();
}
void SQVM::Push(const SQObjectPtr &o) {
    if(_top >= (SQInteger)_stack.size()) {
        SQObjectPtr copy = o;
        ResizeStack(_top + MIN_STACK_OVERHEAD);
        _stack[_top++] = copy;
        return;
    }
    _stack[_top++] = o;
}
SQObjectPtr &SQVM::Top() { return _stack[_top-1]; }
SQObjectPtr &SQVM::PopGet() { return _stack[--_top]; }
SQObjectPtr &SQVM::GetUp(SQInteger n) { return _stack[_top+n]; }
SQObjectPtr &SQVM::GetAt(SQInteger n) { return _stack[n]; }

#ifdef _DEBUG_DUMP
void SQVM::dumpstack(SQInteger stackbase,bool dumpall)
{
    SQInteger size=dumpall?_stack.size():_top;
    SQInteger n=0;
    scprintf(_SC("\n>>>>stack dump<<<<\n"));
    CallInfo &ci=_callsstack[_callsstacksize-1];
    scprintf(_SC("IP: %p\n"),ci._ip);
    scprintf(_SC("prev stack base: %d\n"),ci._prevstkbase);
    scprintf(_SC("prev top: %d\n"),ci._prevtop);
    for(SQInteger i=0;i<size;i++){
        SQObjectPtr &obj=_stack[i];
        if(stackbase==i)scprintf(_SC(">"));else scprintf(_SC(" "));
        scprintf(_SC("[" _PRINT_INT_FMT "]:"),n);
        switch(sq_type(obj)){
        case OT_FLOAT:          scprintf(_SC("FLOAT %.3f"),_float(obj));break;
        case OT_INTEGER:        scprintf(_SC("INTEGER " _PRINT_INT_FMT),_integer(obj));break;
        case OT_BOOL:           scprintf(_SC("BOOL %s"),_integer(obj)?"true":"false");break;
        case OT_STRING:         scprintf(_SC("STRING %s"),_stringval(obj));break;
        case OT_NULL:           scprintf(_SC("NULL"));  break;
        case OT_TABLE:          scprintf(_SC("TABLE %p[%p]"),_table(obj),_table(obj)->_delegate);break;
        case OT_ARRAY:          scprintf(_SC("ARRAY %p"),_array(obj));break;
        case OT_CLOSURE:        scprintf(_SC("CLOSURE [%p]"),_closure(obj));break;
        case OT_NATIVECLOSURE:  scprintf(_SC("NATIVECLOSURE"));break;
        case OT_USERDATA:       scprintf(_SC("USERDATA %p[%p]"),_userdataval(obj),_userdata(obj)->_delegate);break;
        case OT_GENERATOR:      scprintf(_SC("GENERATOR %p"),_generator(obj));break;
        case OT_THREAD:         scprintf(_SC("THREAD [%p]"),_thread(obj));break;
        case OT_USERPOINTER:    scprintf(_SC("USERPOINTER %p"),_userpointer(obj));break;
        case OT_CLASS:          scprintf(_SC("CLASS %p"),_class(obj));break;
        case OT_INSTANCE:       scprintf(_SC("INSTANCE %p"),_instance(obj));break;
        case OT_WEAKREF:        scprintf(_SC("WEAKREF %p"),_weakref(obj));break;
        default:
            assert(0);
            break;
        };
        scprintf(_SC("\n"));
        ++n;
    }
}



#endif
