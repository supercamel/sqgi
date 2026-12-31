/*
    see copyright notice in squirrel.h
*/
#include "sqpcheader.h"
#include "sqvm.h"
#include "sqstring.h"
#include "sqarray.h"
#include "sqtable.h"
#include "squserdata.h"
#include "sqfuncproto.h"
#include "sqclass.h"
#include "sqclosure.h"
#include "sqbytecode.h"
#include <limits.h>
#include <vector>
#ifdef SQ_ENABLE_JIT
#include "jit/sqjit_backend.h"
#include "jit/sqjit_object_plan.h"
#endif


// A native method may skip lookups only while their retained class
// owners stay unchanged. Table and delegate hints do not retain a class.
void SQMemberCache::SetOwner(SQClass *klass)
{
    SQClass *old = sq_type(_owner) == OT_CLASS ? _class(_owner) : NULL;
    if(old == klass) return;
#if defined(SQ_ENABLE_JIT) && SQJIT_HAS_X64_NATIVE
    ++(klass ? klass : old)->_sharedstate->_jit_member_epoch;
#endif
    if(klass) _owner = klass;
    else _owner.Null();
}

const SQChar *IdType2Name(SQObjectType type)
{
    switch(_RAW_TYPE(type))
    {
    case _RT_NULL:return _SC("null");
    case _RT_INTEGER:return _SC("integer");
    case _RT_FLOAT:return _SC("float");
    case _RT_BOOL:return _SC("bool");
    case _RT_STRING:return _SC("string");
    case _RT_TABLE:return _SC("table");
    case _RT_ARRAY:return _SC("array");
    case _RT_GENERATOR:return _SC("generator");
    case _RT_CLOSURE:
    case _RT_NATIVECLOSURE:
        return _SC("function");
    case _RT_USERDATA:
    case _RT_USERPOINTER:
        return _SC("userdata");
    case _RT_THREAD: return _SC("thread");
    case _RT_FUNCPROTO: return _SC("function");
    case _RT_CLASS: return _SC("class");
    case _RT_INSTANCE: return _SC("instance");
    case _RT_WEAKREF: return _SC("weakref");
    case _RT_OUTER: return _SC("outer");
    default:
        return NULL;
    }
}

const SQChar *GetTypeName(const SQObjectPtr &obj1)
{
    return IdType2Name(sq_type(obj1));
}

SQString *SQString::Create(SQSharedState *ss,const SQChar *s,SQInteger len)
{
    SQString *str=ADD_STRING(ss,s,len);
    return str;
}

void SQString::Release()
{
    if(_instringtable) {
        REMOVE_STRING(_sharedstate,this);
    }
    else {
        SQInteger slen = _alloclen;
        SQSharedState *ss = _sharedstate;
        this->~SQString();
        ss->_blocks.Put(this, sizeof(SQString) + sq_rsl(slen));
    }
}

SQString *SQString::CreateUninterned(SQSharedState *ss, SQInteger len, SQInteger alloclen)
{
    if(alloclen < len) {
        alloclen = len;
    }
    SQString *t = (SQString *)ss->_blocks.Take(sizeof(SQString) + sq_rsl(alloclen));
    new (t) SQString;
    t->_sharedstate = ss;
    t->_len = len;
    t->_alloclen = alloclen;
    t->_hash = 0;
    t->_hashvalid = false;
    t->_instringtable = false;
    t->_next = NULL;
    t->_val[len] = _SC('\0');
    return t;
}

SQString *SQString::Slice(SQInteger start, SQInteger length)
{
    if(!length) return _string(_sharedstate->GetEmptyString());
    if(length == _len) return this;
    if(length == 1 && (unsigned char)_val[start] < 128)
        return _string(_sharedstate->GetAsciiCharString((unsigned char)_val[start]));
    SQString *result = CreateUninterned(_sharedstate, length);
    memcpy(result->_val, _val + start, sq_rsl(length));
    return result;
}

SQInteger SQString::Next(const SQObjectPtr &refpos, SQObjectPtr &outkey, SQObjectPtr &outval)
{
    SQInteger idx = (SQInteger)TranslateIndex(refpos);
    while(idx < _len){
        outkey = (SQInteger)idx;
        outval = (SQInteger)((SQUnsignedInteger)(unsigned char)_val[idx]);
        //return idx for the next iteration
        return ++idx;
    }
    //nothing to iterate anymore
    return -1;
}

SQUnsignedInteger TranslateIndex(const SQObjectPtr &idx)
{
    switch(sq_type(idx)){
        case OT_NULL:
            return 0;
        case OT_INTEGER:
            return (SQUnsignedInteger)_integer(idx);
        default: assert(0); break;
    }
    return 0;
}

SQWeakRef *SQRefCounted::GetWeakRef(SQObjectType type)
{
    if(!_weakref) {
        sq_new(_weakref,SQWeakRef);
#if UINTPTR_MAX < UINT64_MAX
        _weakref->_obj._unVal.raw = 0; // clear padding when pointers are narrower than values
#endif
        _weakref->_obj._type = type;
        _weakref->_obj._unVal.pRefCounted = this;
    }
    return _weakref;
}

SQRefCounted::~SQRefCounted()
{
    if(_weakref) {
        _weakref->_obj._type = OT_NULL;
        _weakref->_obj._unVal.raw = 0;
    }
}

void SQWeakRef::Release() {
    if(ISREFCOUNTED(_obj._type)) {
        _obj._unVal.pRefCounted->_weakref = NULL;
    }
    sq_delete(this,SQWeakRef);
}

bool SQDelegable::GetMetaMethod(SQVM *v,SQMetaMethod mm,SQObjectPtr &res) {
    if(_delegate) {
        return _delegate->Get((*_ss(v)->_metamethods)[mm],res);
    }
    return false;
}

bool SQDelegable::SetDelegate(SQTable *mt)
{
    SQTable *temp = mt;
    if(temp == this) return false;
    while (temp) {
        if (temp->_delegate == this) return false; //cycle detected
        temp = temp->_delegate;
    }
    if (mt) __ObjAddRef(mt);
    __ObjRelease(_delegate);
    _delegate = mt;
    return true;
}

bool SQGenerator::Yield(SQVM *v,SQInteger target)
{
    if(_state==eSuspended) { v->Raise_Error(_SC("internal vm error, yielding dead generator"));  return false;}
    if(_state==eDead) { v->Raise_Error(_SC("internal vm error, yielding a dead generator")); return false; }
    SQInteger size = v->_top-v->_stackbase;

    _stack.resize(size);
    SQObject _this = v->_stack[v->_stackbase];
    _stack._vals[0] = ISREFCOUNTED(sq_type(_this)) ? SQObjectPtr(_refcounted(_this)->GetWeakRef(sq_type(_this))) : _this;
    for(SQInteger n =1; n<target; n++) {
        _stack._vals[n] = v->_stack[v->_stackbase+n];
    }
    for(SQInteger j =0; j < size; j++)
    {
        v->_stack[v->_stackbase+j].Null();
    }

    _ci = *v->ci;
    _ci._generator=NULL;
    for(SQInteger i=0;i<_ci._etraps;i++) {
        _etraps.push_back(v->_etraps.top());
        v->_etraps.pop_back();
        // store relative stack base and size in case of resume to other _top
        SQExceptionTrap &et = _etraps.back();
        et._stackbase -= v->_stackbase;
        et._stacksize -= v->_stackbase;
    }
    _state=eSuspended;
    return true;
}

bool SQGenerator::Resume(SQVM *v,SQObjectPtr &dest)
{
    if(_state==eDead){ v->Raise_Error(_SC("resuming dead generator")); return false; }
    if(_state==eRunning){ v->Raise_Error(_SC("resuming active generator")); return false; }
    SQInteger size = _stack.size();
    SQInteger target = &dest - &(v->_stack._vals[v->_stackbase]);
    assert(target>=0 && target<=255);
    SQInteger newbase = v->_top;
    if(!v->EnterFrame(v->_top, v->_top + size, false))
        return false;
    v->ci->_generator   = this;
    v->ci->_target      = (SQInt32)target;
    v->ci->_closure     = _ci._closure;
    v->ci->_ip          = _ci._ip;
    v->ci->_literals    = _ci._literals;
    v->ci->_ncalls      = _ci._ncalls;
    v->ci->_etraps      = _ci._etraps;
    v->ci->_root        = _ci._root;


    for(SQInteger i=0;i<_ci._etraps;i++) {
        v->_etraps.push_back(_etraps.top());
        _etraps.pop_back();
        SQExceptionTrap &et = v->_etraps.back();
        // restore absolute stack base and size
        et._stackbase += newbase;
        et._stacksize += newbase;
    }
    SQObject _this = _stack._vals[0];
    v->_stack[v->_stackbase] = sq_type(_this) == OT_WEAKREF ? _weakref(_this)->_obj : _this;

    for(SQInteger n = 1; n<size; n++) {
        v->_stack[v->_stackbase+n] = _stack._vals[n];
        _stack._vals[n].Null();
    }

    _state=eRunning;
    if (v->_debughook)
        v->CallDebugHook(_SC('c'));

    return true;
}

void SQArray::Extend(const SQArray *a){
    SQInteger xlen;
    if((xlen=a->Size()))
        for(SQInteger i=0;i<xlen;i++)
            Append(a->_values[i]);
}

const SQChar* SQFunctionProto::GetLocal(SQVM *vm,SQUnsignedInteger stackbase,SQUnsignedInteger nseq,SQUnsignedInteger nop)
{
    SQUnsignedInteger nvars=_nlocalvarinfos;
    const SQChar *res=NULL;
    if(nvars>=nseq){
        for(SQUnsignedInteger i=0;i<nvars;i++){
            if(_localvarinfos[i]._start_op<=nop && _localvarinfos[i]._end_op>=nop)
            {
                if(nseq==0){
                    vm->Push(vm->_stack[stackbase+_localvarinfos[i]._pos]);
                    res=_stringval(_localvarinfos[i]._name);
                    break;
                }
                nseq--;
            }
        }
    }
    return res;
}


void SQFunctionProto::InitMemberCaches()
{
    SQInteger sites = 0;
    for(SQInteger ip = 0; ip < _ninstructions; ++ip)
        if(_instructions[ip].op == _OP_GETK || _instructions[ip].op == _OP_PREPCALLK) ++sites;
    // Use the same lookup for dense chains and sparse code. Instructions
    // without a member access have no record, even in a long field chain.
    _membercache.resize(sites);
    _membercache_offsets.resize(_ninstructions, (SQInt32)-1);
    SQInt32 next = 0;
    for(SQInteger ip = 0; ip < _ninstructions; ++ip)
        if(_instructions[ip].op == _OP_GETK || _instructions[ip].op == _OP_PREPCALLK) _membercache_offsets[ip] = next++;
}

SQInteger SQFunctionProto::GetLine(SQInstruction *curr)
{
    if(_nlineinfos <= 0) return -1;
    SQInteger op = (SQInteger)(curr-_instructions);
    SQInteger low = 0;
    SQInteger high = _nlineinfos - 1;
    SQInteger mid = 0;
    while(low <= high)
    {
        mid = low + ((high - low) >> 1);
        SQInteger curop = _lineinfos[mid]._op;
        if(curop > op)
        {
            high = mid - 1;
        }
        else if(curop < op) {
            if(mid < (_nlineinfos - 1)
                && _lineinfos[mid + 1]._op >= op) {
                break;
            }
            low = mid + 1;
        }
        else { //equal
            break;
        }
    }

    while(mid > 0 && _lineinfos[mid]._op >= op) mid--;

    return _lineinfos[mid]._line;
}

SQClosure::~SQClosure()
{
    __ObjRelease(_root);
    __ObjRelease(_env);
    __ObjRelease(_base);
    REMOVE_FROM_CHAIN(&_ss(this)->_gc_chain,this);
}

#define _CHECK_IO(exp)  { if(!exp)return false; }

static SQInteger sq_aux_integer_max()
{
    return (SQInteger)(((SQUnsignedInteger)-1) >> 1);
}

static bool SafeAddSize(SQUnsignedInteger a, SQUnsignedInteger b, SQUnsignedInteger &out)
{
    if(a > (SQUnsignedInteger)-1 - b) {
        return false;
    }
    out = a + b;
    return true;
}

static bool SafeMulCount(SQInteger count, SQUnsignedInteger elem_size, SQUnsignedInteger &out)
{
    if(count < 0) {
        return false;
    }
    SQUnsignedInteger ucount = (SQUnsignedInteger)count;
    if(elem_size != 0 && ucount > (SQUnsignedInteger)-1 / elem_size) {
        return false;
    }
    out = ucount * elem_size;
    return true;
}

static bool AddCountBytes(SQUnsignedInteger &total, SQInteger count, SQUnsignedInteger elem_size)
{
    SQUnsignedInteger bytes;
    if(!SafeMulCount(count, elem_size, bytes)) {
        return false;
    }
    return SafeAddSize(total, bytes, total);
}

static bool GetSerializedStringBytes(HSQUIRRELVM v, SQInteger len, SQInteger &bytes)
{
    const SQUnsignedInteger max_string_bytes = (SQUnsignedInteger)64 * 1024 * 1024;
    SQUnsignedInteger ubytes;
    if(!SafeMulCount(len, (SQUnsignedInteger)sizeof(SQChar), ubytes) ||
        ubytes > (SQUnsignedInteger)sq_aux_integer_max() ||
        ubytes > max_string_bytes) {
        v->Raise_Error(_SC("invalid or corrupted closure stream"));
        return false;
    }
    bytes = (SQInteger)ubytes;
    return true;
}

static bool ValidateFunctionProtoCounts(HSQUIRRELVM v,
    SQInteger ninstructions, SQInteger nliterals, SQInteger nparameters,
    SQInteger nfunctions, SQInteger noutervalues, SQInteger nlineinfos,
    SQInteger nlocalvarinfos, SQInteger ndefaultparams)
{
    const SQUnsignedInteger max_proto_bytes = (SQUnsignedInteger)256 * 1024 * 1024;
    SQUnsignedInteger total = (SQUnsignedInteger)sizeof(SQFunctionProto);

    if(ninstructions <= 0) {
        v->Raise_Error(_SC("invalid or corrupted closure stream"));
        return false;
    }

    if(!AddCountBytes(total, ninstructions - 1, (SQUnsignedInteger)sizeof(SQInstruction)) ||
        !AddCountBytes(total, nliterals, (SQUnsignedInteger)sizeof(SQObjectPtr)) ||
        !AddCountBytes(total, nparameters, (SQUnsignedInteger)sizeof(SQObjectPtr)) ||
        !AddCountBytes(total, nfunctions, (SQUnsignedInteger)sizeof(SQObjectPtr)) ||
        !AddCountBytes(total, noutervalues, (SQUnsignedInteger)sizeof(SQOuterVar)) ||
        !AddCountBytes(total, nlineinfos, (SQUnsignedInteger)sizeof(SQLineInfo)) ||
        !AddCountBytes(total, nlocalvarinfos, (SQUnsignedInteger)sizeof(SQLocalVarInfo)) ||
        !AddCountBytes(total, ndefaultparams, (SQUnsignedInteger)sizeof(SQInteger)) ||
        total > max_proto_bytes) {
        v->Raise_Error(_SC("invalid or corrupted closure stream"));
        return false;
    }
    return true;
}

bool SafeWrite(HSQUIRRELVM v,SQWRITEFUNC write,SQUserPointer up,SQUserPointer dest,SQInteger size)
{
    if(write(up,dest,size) != size) {
        v->Raise_Error(_SC("io error (write function failure)"));
        return false;
    }
    return true;
}

bool SafeRead(HSQUIRRELVM v,SQREADFUNC read,SQUserPointer up,SQUserPointer dest,SQInteger size)
{
    if(size < 0) {
        v->Raise_Error(_SC("invalid or corrupted closure stream"));
        return false;
    }
    if(size && read(up,dest,size) != size) {
        v->Raise_Error(_SC("io error, read function failure, the origin stream could be corrupted/trucated"));
        return false;
    }
    return true;
}

bool WriteTag(HSQUIRRELVM v,SQWRITEFUNC write,SQUserPointer up,SQUnsignedInteger32 tag)
{
    return SafeWrite(v,write,up,&tag,sizeof(tag));
}

bool CheckTag(HSQUIRRELVM v,SQREADFUNC read,SQUserPointer up,SQUnsignedInteger32 tag)
{
    SQUnsignedInteger32 t;
    _CHECK_IO(SafeRead(v,read,up,&t,sizeof(t)));
    if(t != tag){
        v->Raise_Error(_SC("invalid or corrupted closure stream"));
        return false;
    }
    return true;
}

bool WriteObject(HSQUIRRELVM v,SQUserPointer up,SQWRITEFUNC write,SQObjectPtr &o)
{
    SQUnsignedInteger32 _type = (SQUnsignedInteger32)sq_type(o);
    _CHECK_IO(SafeWrite(v,write,up,&_type,sizeof(_type)));
    switch(sq_type(o)){
    case OT_STRING:
        _CHECK_IO(SafeWrite(v,write,up,&_string(o)->_len,sizeof(SQInteger)));
        _CHECK_IO(SafeWrite(v,write,up,_stringval(o),sq_rsl(_string(o)->_len)));
        break;
    case OT_BOOL:
    case OT_INTEGER:
        _CHECK_IO(SafeWrite(v,write,up,&_integer(o),sizeof(SQInteger)));break;
    case OT_FLOAT:
        _CHECK_IO(SafeWrite(v,write,up,&_float(o),sizeof(SQFloat)));break;
    case OT_NULL:
        break;
    default:
        v->Raise_Error(_SC("cannot serialize a %s"),GetTypeName(o));
        return false;
    }
    return true;
}

bool ReadObject(HSQUIRRELVM v,SQUserPointer up,SQREADFUNC read,SQObjectPtr &o)
{
    SQUnsignedInteger32 _type;
    _CHECK_IO(SafeRead(v,read,up,&_type,sizeof(_type)));
    SQObjectType t = (SQObjectType)_type;
    switch(t){
    case OT_STRING:{
        SQInteger len;
        SQInteger bytes;
        _CHECK_IO(SafeRead(v,read,up,&len,sizeof(SQInteger)));
        _CHECK_IO(GetSerializedStringBytes(v, len, bytes));
        _CHECK_IO(SafeRead(v,read,up,_ss(v)->GetScratchPad(bytes),bytes));
        o=SQString::Create(_ss(v),_ss(v)->GetScratchPad(-1),len);
                   }
        break;
    case OT_INTEGER:{
        SQInteger i;
        _CHECK_IO(SafeRead(v,read,up,&i,sizeof(SQInteger))); o = i; break;
                    }
    case OT_BOOL:{
        SQInteger i;
        _CHECK_IO(SafeRead(v,read,up,&i,sizeof(SQInteger))); o._type = OT_BOOL; o._unVal.nInteger = i ? 1 : 0; break;
                    }
    case OT_FLOAT:{
        SQFloat f;
        _CHECK_IO(SafeRead(v,read,up,&f,sizeof(SQFloat))); o = f; break;
                  }
    case OT_NULL:
        o.Null();
        break;
    default:
        v->Raise_Error(_SC("cannot serialize a %s"),IdType2Name(t));
        return false;
    }
    return true;
}

bool SQClosure::Save(SQVM *v,SQUserPointer up,SQWRITEFUNC write)
{
    _CHECK_IO(WriteTag(v,write,up,SQ_CLOSURESTREAM_HEAD));
    _CHECK_IO(WriteTag(v,write,up,sizeof(SQChar)));
    _CHECK_IO(WriteTag(v,write,up,sizeof(SQInteger)));
    _CHECK_IO(WriteTag(v,write,up,sizeof(SQFloat)));
    _CHECK_IO(_function->Save(v,up,write));
    _CHECK_IO(WriteTag(v,write,up,SQ_CLOSURESTREAM_TAIL));
    return true;
}

bool SQClosure::Load(SQVM *v,SQUserPointer up,SQREADFUNC read,SQObjectPtr &ret)
{
    if(sq_type(v->_roottable) != OT_TABLE) {
        v->Raise_Error(_SC("root table must be a table"));
        return false;
    }
    _CHECK_IO(CheckTag(v,read,up,SQ_CLOSURESTREAM_HEAD));
    _CHECK_IO(CheckTag(v,read,up,sizeof(SQChar)));
    _CHECK_IO(CheckTag(v,read,up,sizeof(SQInteger)));
    _CHECK_IO(CheckTag(v,read,up,sizeof(SQFloat)));
    SQObjectPtr func;
    _CHECK_IO(SQFunctionProto::Load(v,up,read,func));
    _CHECK_IO(CheckTag(v,read,up,SQ_CLOSURESTREAM_TAIL));
    SQFunctionProto *fp = _funcproto(func);
    if(fp->_noutervalues != 0 || fp->_ndefaultparams != 0) {
        v->Raise_Error(_SC("invalid or corrupted closure stream"));
        return false;
    }
    ret = SQClosure::Create(_ss(v),fp,_table(v->_roottable)->GetWeakRef(OT_TABLE));
    //FIXME: load an root for this closure
    return true;
}

SQFunctionProto::SQFunctionProto(SQSharedState *ss)
{
#ifdef SQGI_ENABLE_LLVM_SQUIRREL
    _llvm_code = NULL;
    _llvm_entry = NULL;
    _llvm_release = NULL;
#endif
    _stacksize=0;
    _bgenerator=false;
    _jit_tracked=false;
#ifdef SQ_ENABLE_JIT
    _jit = NULL;
#endif
    INIT_CHAIN();ADD_TO_CHAIN(&_ss(this)->_gc_chain,this);
}

SQFunctionProto::~SQFunctionProto()
{
#ifdef SQGI_ENABLE_LLVM_SQUIRREL
    if(_llvm_release) _llvm_release(_llvm_code);
#endif
    if(_jit_tracked && _sharedstate) _sharedstate->_jit_class_epoch++;
    REMOVE_FROM_CHAIN(&_ss(this)->_gc_chain,this);
}

bool SQFunctionProto::Save(SQVM *v,SQUserPointer up,SQWRITEFUNC write)
{
    SQInteger i,nliterals = _nliterals,nparameters = _nparameters;
    SQInteger noutervalues = _noutervalues,nlocalvarinfos = _nlocalvarinfos;
    SQInteger nlineinfos=_nlineinfos,ninstructions = _ninstructions,nfunctions=_nfunctions;
    SQInteger ndefaultparams = _ndefaultparams;
    _CHECK_IO(WriteTag(v,write,up,SQ_CLOSURESTREAM_PART));
    _CHECK_IO(WriteObject(v,up,write,_sourcename));
    _CHECK_IO(WriteObject(v,up,write,_name));
    _CHECK_IO(WriteTag(v,write,up,SQ_CLOSURESTREAM_PART));
    _CHECK_IO(SafeWrite(v,write,up,&nliterals,sizeof(nliterals)));
    _CHECK_IO(SafeWrite(v,write,up,&nparameters,sizeof(nparameters)));
    _CHECK_IO(SafeWrite(v,write,up,&noutervalues,sizeof(noutervalues)));
    _CHECK_IO(SafeWrite(v,write,up,&nlocalvarinfos,sizeof(nlocalvarinfos)));
    _CHECK_IO(SafeWrite(v,write,up,&nlineinfos,sizeof(nlineinfos)));
    _CHECK_IO(SafeWrite(v,write,up,&ndefaultparams,sizeof(ndefaultparams)));
    _CHECK_IO(SafeWrite(v,write,up,&ninstructions,sizeof(ninstructions)));
    _CHECK_IO(SafeWrite(v,write,up,&nfunctions,sizeof(nfunctions)));
    _CHECK_IO(WriteTag(v,write,up,SQ_CLOSURESTREAM_PART));
    for(i=0;i<nliterals;i++){
        _CHECK_IO(WriteObject(v,up,write,_literals[i]));
    }

    _CHECK_IO(WriteTag(v,write,up,SQ_CLOSURESTREAM_PART));
    for(i=0;i<nparameters;i++){
        _CHECK_IO(WriteObject(v,up,write,_parameters[i]));
    }

    _CHECK_IO(WriteTag(v,write,up,SQ_CLOSURESTREAM_PART));
    for(i=0;i<noutervalues;i++){
        // The enum can be smaller than SQUnsignedInteger; never serialize its padding.
        SQUnsignedInteger type = static_cast<SQUnsignedInteger>(_outervalues[i]._type);
        _CHECK_IO(SafeWrite(v,write,up,&type,sizeof(type)));
        _CHECK_IO(WriteObject(v,up,write,_outervalues[i]._src));
        _CHECK_IO(WriteObject(v,up,write,_outervalues[i]._name));
    }

    _CHECK_IO(WriteTag(v,write,up,SQ_CLOSURESTREAM_PART));
    for(i=0;i<nlocalvarinfos;i++){
        SQLocalVarInfo &lvi=_localvarinfos[i];
        _CHECK_IO(WriteObject(v,up,write,lvi._name));
        _CHECK_IO(SafeWrite(v,write,up,&lvi._pos,sizeof(SQUnsignedInteger)));
        _CHECK_IO(SafeWrite(v,write,up,&lvi._start_op,sizeof(SQUnsignedInteger)));
        _CHECK_IO(SafeWrite(v,write,up,&lvi._end_op,sizeof(SQUnsignedInteger)));
    }

    _CHECK_IO(WriteTag(v,write,up,SQ_CLOSURESTREAM_PART));
    _CHECK_IO(SafeWrite(v,write,up,_lineinfos,sizeof(SQLineInfo)*nlineinfos));

    _CHECK_IO(WriteTag(v,write,up,SQ_CLOSURESTREAM_PART));
    _CHECK_IO(SafeWrite(v,write,up,_defaultparams,sizeof(SQInteger)*ndefaultparams));

    _CHECK_IO(WriteTag(v,write,up,SQ_CLOSURESTREAM_PART));
    _CHECK_IO(SafeWrite(v,write,up,_instructions,sizeof(SQInstruction)*ninstructions));

    _CHECK_IO(WriteTag(v,write,up,SQ_CLOSURESTREAM_PART));
    for(i=0;i<nfunctions;i++){
        _CHECK_IO(_funcproto(_functions[i])->Save(v,up,write));
    }
    _CHECK_IO(SafeWrite(v,write,up,&_stacksize,sizeof(_stacksize)));
    _CHECK_IO(SafeWrite(v,write,up,&_bgenerator,sizeof(_bgenerator)));
    _CHECK_IO(SafeWrite(v,write,up,&_varparams,sizeof(_varparams)));
    return true;
}

static bool VerifyLoadedFunctionProto(SQVM *v, SQFunctionProto *f)
{
    auto fail = [&]() -> bool {
        v->Raise_Error(_SC("invalid or corrupted closure stream"));
        return false;
    };
    if(f->_stacksize <= 0 || f->_stacksize > MAX_FUNC_STACKSIZE) return fail();
    if(f->_ninstructions <= 0) return fail();
    if(f->_nparameters < 0 || f->_nparameters > f->_stacksize) return fail();
    if(f->_varparams != 0 && f->_varparams != 1) return fail();
    if(f->_varparams && f->_nparameters < 1) return fail();
    if(f->_ndefaultparams < 0 || f->_ndefaultparams > f->_nparameters) return fail();
    if(f->_varparams && f->_ndefaultparams != 0) return fail();
    if(sq_type(f->_sourcename) != OT_STRING && sq_type(f->_sourcename) != OT_NULL) return fail();
    if(sq_type(f->_name) != OT_STRING && sq_type(f->_name) != OT_NULL) return fail();
    for(SQInteger i = 0; i < f->_nparameters; ++i) {
        if(sq_type(f->_parameters[i]) != OT_STRING && sq_type(f->_parameters[i]) != OT_NULL) return fail();
    }
    for(SQInteger i = 0; i < f->_ndefaultparams; ++i) {
        if(f->_defaultparams[i] < 0 || f->_defaultparams[i] >= MAX_FUNC_STACKSIZE) return fail();
    }
    for(SQInteger i = 0; i < f->_noutervalues; ++i) {
        const SQOuterVar &ov = f->_outervalues[i];
        if(ov._type != otLOCAL && ov._type != otOUTER) return fail();
        if(sq_type(ov._src) != OT_INTEGER) return fail();
        if(_integer(ov._src) < 0 || _integer(ov._src) >= MAX_FUNC_STACKSIZE) return fail();
        if(sq_type(ov._name) != OT_STRING) return fail();
    }
    for(SQInteger i = 0; i < f->_nlocalvarinfos; ++i) {
        const SQLocalVarInfo &lvi = f->_localvarinfos[i];
        if(sq_type(lvi._name) != OT_STRING) return fail();
        if(lvi._pos >= (SQUnsignedInteger)f->_stacksize) return fail();
        if(lvi._start_op > (SQUnsignedInteger)f->_ninstructions ||
           lvi._end_op > (SQUnsignedInteger)f->_ninstructions) return fail();
    }

    const SQInteger ninst = f->_ninstructions;
    for(SQInteger ip = 0; ip < ninst; ++ip) {
        const SQInstruction &inst = f->_instructions[ip];
        if(inst.op > _OP_CLOSE) return fail();
        SQBytecodeFacts facts = sq_bytecode_facts(inst, ip, f->_stacksize);
        if(!facts.valid) return fail();
        SQInteger target = -1;
        if(sq_bytecode_branch_target(inst, ip, target)) {
            if(target < 0 || target >= ninst) return fail();
        }
        if(ip == ninst - 1 && facts.fallthrough) return fail();

        switch(inst.op) {
        case _OP_LOAD:
        case _OP_PREPCALLK:
        case _OP_GETK:
            if(inst._arg1 < 0 || inst._arg1 >= f->_nliterals) return fail();
            break;
        case _OP_DLOAD:
            if(inst._arg1 < 0 || inst._arg1 >= f->_nliterals ||
               (SQInteger)inst._arg3 >= f->_nliterals) return fail();
            break;
        case _OP_EQ:
        case _OP_NE:
            if(inst._arg3 != 0 && (inst._arg1 < 0 || inst._arg1 >= f->_nliterals)) return fail();
            break;
        case _OP_APPENDARRAY:
            if(inst._arg2 == AAT_LITERAL && (inst._arg1 < 0 || inst._arg1 >= f->_nliterals)) return fail();
            break;
        case _OP_GETOUTER:
        case _OP_SETOUTER:
            if(inst._arg1 < 0 || inst._arg1 >= f->_noutervalues) return fail();
            break;
        case _OP_CLOSURE: {
            if(inst._arg1 < 0 || inst._arg1 >= f->_nfunctions) return fail();
            if(inst._arg2 != 0xFF && inst._arg2 >= f->_stacksize) return fail();
            SQFunctionProto *child = _funcproto(f->_functions[inst._arg1]);
            for(SQInteger k = 0; k < child->_noutervalues; ++k) {
                const SQOuterVar &ov = child->_outervalues[k];
                SQInteger idx = _integer(ov._src);
                if(ov._type == otLOCAL && idx >= f->_stacksize) return fail();
                if(ov._type == otOUTER && idx >= f->_noutervalues) return fail();
            }
            for(SQInteger k = 0; k < child->_ndefaultparams; ++k) {
                if(child->_defaultparams[k] >= f->_stacksize) return fail();
            }
            break;
        }
        case _OP_CALL:
        case _OP_TAILCALL:
            if(inst._arg3 == 0 && inst._arg2 >= f->_stacksize) return fail();
            break;
        case _OP_NEWOBJ:
            if((inst._arg3 == NOT_TABLE || inst._arg3 == NOT_ARRAY) &&
               (inst._arg1 < 0 || inst._arg1 > (INT_MAX / 16))) return fail();
            break;
        case _OP_YIELD:
            if(!f->_bgenerator) return fail();
            if(inst._arg0 != 0xFF && inst._arg0 >= f->_stacksize) return fail();
            if(inst._arg1 != MAX_FUNC_STACKSIZE && (inst._arg1 < 0 || inst._arg1 >= f->_stacksize)) return fail();
            if(inst._arg2 >= f->_stacksize) return fail();
            break;
        case _OP_POPTRAP:
            if(inst._arg0 == 0) return fail();
            break;
        default:
            break;
        }
    }

    std::vector<SQInteger> trap_depth(ninst, -1);
    std::vector<SQInteger> work;
    trap_depth[0] = 0;
    work.push_back(0);
    while(!work.empty()) {
        SQInteger ip = work.back();
        work.pop_back();
        SQInteger depth = trap_depth[ip];
        const SQInstruction &inst = f->_instructions[ip];
        SQInteger next_depth = depth;
        SQInteger handler_depth = depth;
        if(inst.op == _OP_PUSHTRAP) {
            if(depth >= 256) return fail();
            next_depth = depth + 1;
        } else if(inst.op == _OP_POPTRAP) {
            if((SQInteger)inst._arg0 > depth) return fail();
            next_depth = depth - (SQInteger)inst._arg0;
        }
        auto visit = [&](SQInteger dst, SQInteger d) -> bool {
            if(dst < 0 || dst >= ninst) return false;
            if(trap_depth[dst] == -1) {
                trap_depth[dst] = d;
                work.push_back(dst);
            } else if(trap_depth[dst] != d) {
                return false;
            }
            return true;
        };
        if(sq_bytecode_fallthrough(inst)) {
            if(!visit(ip + 1, next_depth)) return fail();
        }
        SQInteger target = -1;
        if(sq_bytecode_branch_target(inst, ip, target)) {
            SQInteger d = (inst.op == _OP_PUSHTRAP) ? handler_depth : next_depth;
            if(!visit(target, d)) return fail();
        }
    }
    return true;
}

static bool LoadFunctionProtoWithDepth(SQVM *v,SQUserPointer up,SQREADFUNC read,SQObjectPtr &ret,SQInteger depth)
{
    if(depth > 64) {
        v->Raise_Error(_SC("invalid or corrupted closure stream"));
        return false;
    }
    SQInteger i, nliterals,nparameters;
    SQInteger noutervalues ,nlocalvarinfos ;
    SQInteger nlineinfos,ninstructions ,nfunctions,ndefaultparams ;
    SQObjectPtr sourcename, name;
    SQObjectPtr o;
    _CHECK_IO(CheckTag(v,read,up,SQ_CLOSURESTREAM_PART));
    _CHECK_IO(ReadObject(v, up, read, sourcename));
    _CHECK_IO(ReadObject(v, up, read, name));

    _CHECK_IO(CheckTag(v,read,up,SQ_CLOSURESTREAM_PART));
    _CHECK_IO(SafeRead(v,read,up, &nliterals, sizeof(nliterals)));
    _CHECK_IO(SafeRead(v,read,up, &nparameters, sizeof(nparameters)));
    _CHECK_IO(SafeRead(v,read,up, &noutervalues, sizeof(noutervalues)));
    _CHECK_IO(SafeRead(v,read,up, &nlocalvarinfos, sizeof(nlocalvarinfos)));
    _CHECK_IO(SafeRead(v,read,up, &nlineinfos, sizeof(nlineinfos)));
    _CHECK_IO(SafeRead(v,read,up, &ndefaultparams, sizeof(ndefaultparams)));
    _CHECK_IO(SafeRead(v,read,up, &ninstructions, sizeof(ninstructions)));
    _CHECK_IO(SafeRead(v,read,up, &nfunctions, sizeof(nfunctions)));

    _CHECK_IO(ValidateFunctionProtoCounts(v,ninstructions,nliterals,nparameters,
            nfunctions,noutervalues,nlineinfos,nlocalvarinfos,ndefaultparams));

    SQFunctionProto *f = SQFunctionProto::Create(_opt_ss(v),ninstructions,nliterals,nparameters,
            nfunctions,noutervalues,nlineinfos,nlocalvarinfos,ndefaultparams);
    if(!f) {
        v->Raise_Error(_SC("out of memory"));
        return false;
    }
    SQObjectPtr proto = f; //gets a ref in case of failure
    f->_sourcename = sourcename;
    f->_name = name;

    _CHECK_IO(CheckTag(v,read,up,SQ_CLOSURESTREAM_PART));

    for(i = 0;i < nliterals; i++){
        _CHECK_IO(ReadObject(v, up, read, o));
        f->_literals[i] = o;
    }
    _CHECK_IO(CheckTag(v,read,up,SQ_CLOSURESTREAM_PART));

    for(i = 0; i < nparameters; i++){
        _CHECK_IO(ReadObject(v, up, read, o));
        f->_parameters[i] = o;
    }
    _CHECK_IO(CheckTag(v,read,up,SQ_CLOSURESTREAM_PART));

    for(i = 0; i < noutervalues; i++){
        SQUnsignedInteger type;
        SQObjectPtr name;
        _CHECK_IO(SafeRead(v,read,up, &type, sizeof(SQUnsignedInteger)));
        _CHECK_IO(ReadObject(v, up, read, o));
        _CHECK_IO(ReadObject(v, up, read, name));
        f->_outervalues[i] = SQOuterVar(name,o, (SQOuterType)type);
    }
    _CHECK_IO(CheckTag(v,read,up,SQ_CLOSURESTREAM_PART));

    for(i = 0; i < nlocalvarinfos; i++){
        SQLocalVarInfo lvi;
        _CHECK_IO(ReadObject(v, up, read, lvi._name));
        _CHECK_IO(SafeRead(v,read,up, &lvi._pos, sizeof(SQUnsignedInteger)));
        _CHECK_IO(SafeRead(v,read,up, &lvi._start_op, sizeof(SQUnsignedInteger)));
        _CHECK_IO(SafeRead(v,read,up, &lvi._end_op, sizeof(SQUnsignedInteger)));
        f->_localvarinfos[i] = lvi;
    }
    _CHECK_IO(CheckTag(v,read,up,SQ_CLOSURESTREAM_PART));
    _CHECK_IO(SafeRead(v,read,up, f->_lineinfos, sizeof(SQLineInfo)*nlineinfos));

    _CHECK_IO(CheckTag(v,read,up,SQ_CLOSURESTREAM_PART));
    _CHECK_IO(SafeRead(v,read,up, f->_defaultparams, sizeof(SQInteger)*ndefaultparams));

    _CHECK_IO(CheckTag(v,read,up,SQ_CLOSURESTREAM_PART));
    _CHECK_IO(SafeRead(v,read,up, f->_instructions, sizeof(SQInstruction)*ninstructions));

    _CHECK_IO(CheckTag(v,read,up,SQ_CLOSURESTREAM_PART));
    for(i = 0; i < nfunctions; i++){
        _CHECK_IO(LoadFunctionProtoWithDepth(v, up, read, o, depth + 1));
        f->_functions[i] = o;
    }
    _CHECK_IO(SafeRead(v,read,up, &f->_stacksize, sizeof(f->_stacksize)));
    unsigned char bgen_raw[sizeof(f->_bgenerator)];
    _CHECK_IO(SafeRead(v,read,up, bgen_raw, sizeof(bgen_raw)));
    bool bgen = false;
    for(size_t b = 0; b < sizeof(bgen_raw); ++b) {
        if(bgen_raw[b] != 0) bgen = true;
    }
    f->_bgenerator = bgen;
    _CHECK_IO(SafeRead(v,read,up, &f->_varparams, sizeof(f->_varparams)));

    _CHECK_IO(VerifyLoadedFunctionProto(v, f));
    SQByteLoad::Prepare(f);
    ret = f;
    return true;
}

bool SQFunctionProto::Load(SQVM *v,SQUserPointer up,SQREADFUNC read,SQObjectPtr &ret)
{
    return LoadFunctionProtoWithDepth(v, up, read, ret, 0);
}

#ifndef NO_GARBAGE_COLLECTOR

#define START_MARK()    if(!(_uiRef&MARK_FLAG)){ \
        _uiRef|=MARK_FLAG;

#define END_MARK() RemoveFromChain(&_sharedstate->_gc_chain, this); \
        AddToChain(chain, this); }

void SQVM::Mark(SQCollectable **chain)
{
    START_MARK()
        SQSharedState::MarkObject(_lasterror,chain);
        SQSharedState::MarkObject(_errorhandler,chain);
        SQSharedState::MarkObject(_debughook_closure,chain);
        SQSharedState::MarkObject(_roottable, chain);
        SQSharedState::MarkObject(temp_reg, chain);
        for(SQUnsignedInteger i = 0; i < _stack.size(); i++) SQSharedState::MarkObject(_stack[i], chain);
        for(SQInteger k = 0; k < _callsstacksize; k++) SQSharedState::MarkObject(_callsstack[k]._closure, chain);
    END_MARK()
}

void SQArray::Mark(SQCollectable **chain)
{
    START_MARK()
        SQInteger len = _values.size();
        for(SQInteger i = 0;i < len; i++) SQSharedState::MarkObject(_values[i], chain);
    END_MARK()
}
void SQTable::Mark(SQCollectable **chain)
{
    START_MARK()
        if(_delegate) _delegate->Mark(chain);
        SQInteger len = _numofnodes;
        for(SQInteger i = 0; i < len; i++){
            SQSharedState::MarkObject(_nodes[i].key, chain);
            SQSharedState::MarkObject(_nodes[i].val, chain);
        }
    END_MARK()
}

void SQClass::Mark(SQCollectable **chain)
{
    START_MARK()
        _members->Mark(chain);
        if(_base) _base->Mark(chain);
        SQSharedState::MarkObject(_attributes, chain);
        for(SQUnsignedInteger i =0; i< _defaultvalues.size(); i++) {
            SQSharedState::MarkObject(_defaultvalues[i].val, chain);
            SQSharedState::MarkObject(_defaultvalues[i].attrs, chain);
        }
        for(SQUnsignedInteger j =0; j< _methods.size(); j++) {
            SQSharedState::MarkObject(_methods[j].val, chain);
            SQSharedState::MarkObject(_methods[j].attrs, chain);
        }
        for(SQUnsignedInteger k =0; k< MT_LAST; k++) {
            SQSharedState::MarkObject(_metamethods[k], chain);
        }
    END_MARK()
}

void SQInstance::Mark(SQCollectable **chain)
{
    START_MARK()
        _class->Mark(chain);
        SQUnsignedInteger nvalues = _class->_defaultvalues.size();
        for(SQUnsignedInteger i =0; i< nvalues; i++) {
            SQSharedState::MarkObject(_values[i], chain);
        }
    END_MARK()
}

void SQGenerator::Mark(SQCollectable **chain)
{
    START_MARK()
        for(SQUnsignedInteger i = 0; i < _stack.size(); i++) SQSharedState::MarkObject(_stack[i], chain);
        SQSharedState::MarkObject(_closure, chain);
    END_MARK()
}

void SQFunctionProto::Mark(SQCollectable **chain)
{
    START_MARK()
#ifdef SQ_ENABLE_JIT
        if(_jit && _jit->_entry && _jit->_entry->_object_plan) _jit->_entry->_object_plan->Mark(chain);
#endif
        for(SQInteger i = 0; i < _nliterals; i++) SQSharedState::MarkObject(_literals[i], chain);
        for(SQInteger k = 0; k < _nfunctions; k++) SQSharedState::MarkObject(_functions[k], chain);
        for(SQUnsignedInteger c = 0; c < _membercache.size(); c++) {
            SQSharedState::MarkObject(_membercache[c]._owner, chain);
        }
    END_MARK()
}

void SQClosure::Mark(SQCollectable **chain)
{
    START_MARK()
        if(_base) _base->Mark(chain);
        SQFunctionProto *fp = _function;
        fp->Mark(chain);
        for(SQInteger i = 0; i < fp->_noutervalues; i++) SQSharedState::MarkObject(_outervalues[i], chain);
        for(SQInteger k = 0; k < fp->_ndefaultparams; k++) SQSharedState::MarkObject(_defaultparams[k], chain);
    END_MARK()
}

void SQNativeClosure::Mark(SQCollectable **chain)
{
    START_MARK()
        for(SQUnsignedInteger i = 0; i < _noutervalues; i++) SQSharedState::MarkObject(OuterValues()[i], chain);
    END_MARK()
}

void SQOuter::Mark(SQCollectable **chain)
{
    START_MARK()
    /* If the valptr points to a closed value, that value is alive */
    if(_valptr == &_value) {
      SQSharedState::MarkObject(_value, chain);
    }
    END_MARK()
}

void SQUserData::Mark(SQCollectable **chain){
    START_MARK()
        if(_delegate) _delegate->Mark(chain);
    END_MARK()
}

void SQCollectable::UnMark() { _uiRef&=~MARK_FLAG; }

#endif

