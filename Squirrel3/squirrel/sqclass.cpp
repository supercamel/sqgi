/*
    see copyright notice in squirrel.h
*/
#include "sqpcheader.h"
#include "sqvm.h"
#include "sqtable.h"
#include "sqclass.h"
#include "sqfuncproto.h"
#include "sqclosure.h"



SQClass::SQClass(SQSharedState *ss,SQClass *base)
{
    _base = base;
    _typetag = 0;
    _hook = NULL;
    _udsize = 0;
    _locked = false;
    _jit_tracked = false;
    _all_scalar_defaults = false;
    _mt_get_ignores_string = -1;
    _instance_freelist = NULL;
    _instance_freelist_count = 0;
    _constructoridx = -1;
    if(_base) {
        _constructoridx = _base->_constructoridx;
        _udsize = _base->_udsize;
        _defaultvalues.copy(base->_defaultvalues);
        _methods.copy(base->_methods);
        _COPY_VECTOR(_metamethods,base->_metamethods,MT_LAST);
        __ObjAddRef(_base);
    }
    _members = base?base->_members->Clone() : SQTable::Create(ss,0);
    __ObjAddRef(_members);

    INIT_CHAIN();
    ADD_TO_CHAIN(&_sharedstate->_gc_chain, this);
}

void SQClass::Finalize() {
    while(_instance_freelist) {
        SQInstance *inst = _instance_freelist;
        _instance_freelist = (SQInstance *)inst->_userpointer;
        SQ_CONTAINER_FREE(_opt_ss(this), inst, inst->_memsize);
    }
    _instance_freelist_count = 64; // sentinel: do not recycle into finalized class
    _attributes.Null();
    _NULL_SQOBJECT_VECTOR(_defaultvalues,_defaultvalues.size());
    _methods.resize(0);
    _NULL_SQOBJECT_VECTOR(_metamethods,MT_LAST);
    __ObjRelease(_members);
    if(_base) {
        __ObjRelease(_base);
    }
}

SQClass::~SQClass()
{
    if(_jit_tracked && _sharedstate) _sharedstate->_jit_class_epoch++;
    REMOVE_FROM_CHAIN(&_sharedstate->_gc_chain, this);
    Finalize();
}

bool SQClass::NewSlot(SQSharedState *ss,const SQObjectPtr &key,const SQObjectPtr &val,bool bstatic)
{
    SQObjectPtr temp;
    bool belongs_to_static_table = sq_type(val) == OT_CLOSURE || sq_type(val) == OT_NATIVECLOSURE || bstatic;
    if(_locked && !belongs_to_static_table)
        return false; //the class already has an instance so cannot be modified
    if(_members->Get(key,temp) && _isfield(temp)) //overrides the default value
    {
        // A static replacement can change a locked class's scalar default
        // into an owner. Recycled instances must retain the new reference.
        if(ISREFCOUNTED(sq_type(val))) _all_scalar_defaults = false;
        _defaultvalues[_member_idx(temp)].val = val;
        ss->_jit_class_epoch++;
        return true;
    }
	if (_members->CountUsed() >= MEMBER_MAX_COUNT) {
		return false;
	}
    if(belongs_to_static_table) {
        SQInteger mmidx;
        if((sq_type(val) == OT_CLOSURE || sq_type(val) == OT_NATIVECLOSURE) &&
            (mmidx = ss->GetMetaMethodIdxByName(key)) != -1) {
            _metamethods[mmidx] = val;
        }
        else {
            SQObjectPtr theval = val;
            if(_base && sq_type(val) == OT_CLOSURE) {
                theval = _closure(val)->Clone();
                _closure(theval)->_base = _base;
                __ObjAddRef(_base); //ref for the closure
            }
            if(sq_type(temp) == OT_NULL) {
                bool isconstructor;
                SQVM::IsEqual(ss->_constructoridx, key, isconstructor);
                if(isconstructor) {
                    _constructoridx = (SQInteger)_methods.size();
                }
                SQClassMember m;
                m.val = theval;
                _members->NewSlot(key,SQObjectPtr(_make_method_idx(_methods.size())));
                _methods.push_back(m);
            }
            else {
                _methods[_member_idx(temp)].val = theval;
            }
        }
        _mt_get_ignores_string = -1;
        ss->_jit_class_epoch++;
        return true;
    }
    SQClassMember m;
    m.val = val;
    _members->NewSlot(key,SQObjectPtr(_make_field_idx(_defaultvalues.size())));
    _defaultvalues.push_back(m);
    _mt_get_ignores_string = -1;
    ss->_jit_class_epoch++;
    return true;
}

bool SQClass::MtGetIgnoresString()
{
    if(_mt_get_ignores_string != -1) return _mt_get_ignores_string != 0;
    if(sq_type(_metamethods[MT_GET]) == OT_NULL) {
        _mt_get_ignores_string = 1;
        return true;
    }
    if(sq_type(_metamethods[MT_GET]) != OT_CLOSURE) {
        _mt_get_ignores_string = 0;
        return false;
    }
    SQFunctionProto *fp = _closure(_metamethods[MT_GET])->_function;
    if(!fp || fp->_nparameters != 2 || fp->_varparams || fp->_bgenerator || fp->_ninstructions < 4) {
        _mt_get_ignores_string = 0;
        return false;
    }
    SQInteger N = fp->_ninstructions;
    SQInteger ip = 0;
    while(ip < N && fp->_instructions[ip].op == _OP_LINE) ip++;
    if(ip >= N || fp->_instructions[ip].op != _OP_TYPEOF || fp->_instructions[ip]._arg1 != 1) {
        _mt_get_ignores_string = 0;
        return false;
    }
    SQInteger treg = fp->_instructions[ip]._arg0;
    ip++;
    while(ip < N && fp->_instructions[ip].op == _OP_LINE) ip++;
    SQInteger lreg = -1;
    SQObjectPtr lit_val;
    if(ip < N && fp->_instructions[ip].op == _OP_LOAD &&
       fp->_instructions[ip]._arg1 >= 0 && fp->_instructions[ip]._arg1 < fp->_nliterals &&
       sq_type(fp->_literals[fp->_instructions[ip]._arg1]) == OT_STRING) {
        lreg = fp->_instructions[ip]._arg0;
        lit_val = fp->_literals[fp->_instructions[ip]._arg1];
        ip++;
        while(ip < N && fp->_instructions[ip].op == _OP_LINE) ip++;
    }
    if(ip >= N || (fp->_instructions[ip].op != _OP_EQ && fp->_instructions[ip].op != _OP_NE)) {
        _mt_get_ignores_string = 0;
        return false;
    }
    const SQInstruction &cmp = fp->_instructions[ip];
    bool is_eq = (cmp.op == _OP_EQ);
    SQObjectPtr cmp_str;
    if(cmp._arg3 != 0) {
        if(cmp._arg2 != treg || cmp._arg1 < 0 || cmp._arg1 >= fp->_nliterals ||
           sq_type(fp->_literals[cmp._arg1]) != OT_STRING) {
            _mt_get_ignores_string = 0;
            return false;
        }
        cmp_str = fp->_literals[cmp._arg1];
    } else {
        if(lreg < 0 || !((cmp._arg2 == treg && cmp._arg1 == lreg) || (cmp._arg2 == lreg && cmp._arg1 == treg))) {
            _mt_get_ignores_string = 0;
            return false;
        }
        cmp_str = lit_val;
    }
    if(sq_type(cmp_str) != OT_STRING ||
       (_string(cmp_str)->_len == 6 && scstrcmp(_stringval(cmp_str), _SC("string")) == 0)) {
        _mt_get_ignores_string = 0;
        return false;
    }
    SQInteger eqreg = cmp._arg0;
    ip++;
    while(ip < N && fp->_instructions[ip].op == _OP_LINE) ip++;
    if(ip >= N || fp->_instructions[ip].op != _OP_JZ || fp->_instructions[ip]._arg0 != eqreg) {
        _mt_get_ignores_string = 0;
        return false;
    }
    // For _OP_EQ ("integer" == typeof(string) is false), _OP_JZ jumps to miss_ip.
    // For _OP_NE ("integer" != typeof(string) is true), _OP_JZ falls through to ip + 1.
    SQInteger miss_ip = is_eq ? (ip + 1 + fp->_instructions[ip]._arg1) : (ip + 1);
    if(miss_ip < 0 || miss_ip >= N) {
        _mt_get_ignores_string = 0;
        return false;
    }
    while(miss_ip < N && fp->_instructions[miss_ip].op == _OP_LINE) miss_ip++;
    if(miss_ip >= N) {
        _mt_get_ignores_string = 0;
        return false;
    }
    SQInteger nreg = -1;
    const SQInstruction &lni = fp->_instructions[miss_ip];
    if(lni.op == _OP_LOADNULLS && lni._arg1 >= 1) {
        nreg = lni._arg0;
    } else if(lni.op == _OP_LOAD && lni._arg1 >= 0 && lni._arg1 < fp->_nliterals &&
              sq_type(fp->_literals[lni._arg1]) == OT_NULL) {
        nreg = lni._arg0;
    } else {
        _mt_get_ignores_string = 0;
        return false;
    }
    miss_ip++;
    while(miss_ip < N && fp->_instructions[miss_ip].op == _OP_LINE) miss_ip++;
    if(miss_ip < N && fp->_instructions[miss_ip].op == _OP_THROW && fp->_instructions[miss_ip]._arg0 == nreg) {
        _mt_get_ignores_string = 1;
        return true;
    }
    _mt_get_ignores_string = 0;
    return false;
}

SQInstance *SQClass::CreateInstance()
{
    if(!_locked) Lock();
    return SQInstance::Create(_opt_ss(this),this);
}

SQInteger SQClass::Next(const SQObjectPtr &refpos, SQObjectPtr &outkey, SQObjectPtr &outval)
{
    SQObjectPtr oval;
    SQInteger idx = _members->Next(false,refpos,outkey,oval);
    if(idx != -1) {
        if(_ismethod(oval)) {
            outval = _methods[_member_idx(oval)].val;
        }
        else {
            SQObjectPtr &o = _defaultvalues[_member_idx(oval)].val;
            outval = _realval(o);
        }
    }
    return idx;
}

bool SQClass::SetAttributes(const SQObjectPtr &key,const SQObjectPtr &val)
{
    SQObjectPtr idx;
    if(_members->Get(key,idx)) {
        if(_isfield(idx))
            _defaultvalues[_member_idx(idx)].attrs = val;
        else
            _methods[_member_idx(idx)].attrs = val;
        return true;
    }
    return false;
}

bool SQClass::GetAttributes(const SQObjectPtr &key,SQObjectPtr &outval)
{
    SQObjectPtr idx;
    if(_members->Get(key,idx)) {
        outval = (_isfield(idx)?_defaultvalues[_member_idx(idx)].attrs:_methods[_member_idx(idx)].attrs);
        return true;
    }
    return false;
}

///////////////////////////////////////////////////////////////////////
void SQInstance::Init(SQSharedState *ss)
{
    _userpointer = NULL;
    _hook = NULL;
    __ObjAddRef(_class);
    _delegate = _class->_members;
    INIT_CHAIN();
    ADD_TO_CHAIN(&_sharedstate->_gc_chain, this);
}

SQInstance::SQInstance(SQSharedState *ss, SQClass *c, SQInteger memsize)
{
    _memsize = memsize;
    _class = c;
    SQUnsignedInteger nvalues = _class->_defaultvalues.size();
    for(SQUnsignedInteger n = 0; n < nvalues; n++) {
        new (&_values[n]) SQObjectPtr(_class->_defaultvalues[n].val);
    }
    Init(ss);
}

SQInstance::SQInstance(SQSharedState *ss, SQInstance *i, SQInteger memsize)
{
    _memsize = memsize;
    _class = i->_class;
    SQUnsignedInteger nvalues = _class->_defaultvalues.size();
    for(SQUnsignedInteger n = 0; n < nvalues; n++) {
        new (&_values[n]) SQObjectPtr(i->_values[n]);
    }
    Init(ss);
}

void SQInstance::Reinit(SQSharedState *ss, SQClass *theclass)
{
    _uiRef = 0;
    _weakref = NULL;
    _class = theclass;
    SQUnsignedInteger nvalues = theclass->_defaultvalues.size();
    const SQClassMember *defs = theclass->_defaultvalues._vals;
    if(theclass->_all_scalar_defaults) {
        for(SQUnsignedInteger n = 0; n < nvalues; n++) {
            _values[n]._type = defs[n].val._type;
            _values[n]._unVal = defs[n].val._unVal;
        }
    } else {
        for(SQUnsignedInteger n = 0; n < nvalues; n++) {
            const SQObjectPtr &def = defs[n].val;
            _values[n]._type = def._type;
            _values[n]._unVal = def._unVal;
            __AddRef(def._type, def._unVal);
        }
    }
    Init(ss);
}

void SQInstance::Recycle(SQClass *cls)
{
    REMOVE_FROM_CHAIN(&_sharedstate->_gc_chain, this);
    SQUnsignedInteger nvalues = cls->_defaultvalues.size();
    _class = NULL;
    _delegate = NULL;
    _NULL_SQOBJECT_VECTOR(_values, nvalues);
    // Re-check AFTER nulling _values, because nested releases may have dropped cls->_uiRef or filled the freelist!
    if(cls->_uiRef > 1 && cls->_instance_freelist_count < 64) {
        _userpointer = (SQUserPointer)cls->_instance_freelist;
        cls->_instance_freelist = this;
        cls->_instance_freelist_count++;
        __ObjRelease(cls);
    } else {
        SQInteger size = _memsize;
        __ObjRelease(cls);
        SQ_CONTAINER_FREE(_opt_ss(this), this, size);
    }
}

void SQInstance::Finalize()
{
    SQUnsignedInteger nvalues = _class->_defaultvalues.size();
    __ObjRelease(_class);
    _NULL_SQOBJECT_VECTOR(_values,nvalues);
}

SQInstance::~SQInstance()
{
    REMOVE_FROM_CHAIN(&_sharedstate->_gc_chain, this);
    if(_class){ Finalize(); } //if _class is null it was already finalized by the GC
}

bool SQInstance::GetMetaMethod(SQVM* SQ_UNUSED_ARG(v),SQMetaMethod mm,SQObjectPtr &res)
{
    if(sq_type(_class->_metamethods[mm]) != OT_NULL) {
        res = _class->_metamethods[mm];
        return true;
    }
    return false;
}

bool SQInstance::InstanceOf(SQClass *trg)
{
    SQClass *parent = _class;
    while(parent != NULL) {
        if(parent == trg)
            return true;
        parent = parent->_base;
    }
    return false;
}
