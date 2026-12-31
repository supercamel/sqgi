/*
    see copyright notice in squirrel.h
*/
#include "sqpcheader.h"
#include "sqnativebuiltins.h"
#include "sqvm.h"
#include "sqstring.h"
#include "sqstringsplit.h"
#include "sqtable.h"
#include "sqarray.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqclass.h"
#include <stdlib.h>
#include <stdarg.h>
#include <ctype.h>
#include <map>
#include <deque>
#include <string>
#include <unordered_map>
#include <limits.h>

struct AsyncPendingInvocation {
    SQObjectPtr generator;
    SQObjectPtr callback;
    SQBool has_callback;
};

struct AsyncPendingEntry {
    SQObjectPtr closure_weakref;
    std::deque<AsyncPendingInvocation> queue;
};

typedef std::map<SQWeakRef *, AsyncPendingEntry> AsyncPendingMap;

static AsyncPendingMap *async_pending_get(SQSharedState *ss, bool create)
{
    if(!ss->_async_pending && create) {
        ss->_async_pending = new AsyncPendingMap();
    }
    return static_cast<AsyncPendingMap *>(ss->_async_pending);
}

void sq_async_pending_destroy(SQSharedState *ss)
{
    if(ss->_async_pending) {
        delete static_cast<AsyncPendingMap *>(ss->_async_pending);
        ss->_async_pending = NULL;
    }
}

#ifndef NO_GARBAGE_COLLECTOR
void sq_async_pending_mark(SQSharedState *ss, SQCollectable **chain)
{
    AsyncPendingMap *map = static_cast<AsyncPendingMap *>(ss->_async_pending);
    if(!map) return;
    for(AsyncPendingMap::iterator it = map->begin(); it != map->end(); ++it) {
        for(size_t i = 0; i < it->second.queue.size(); ++i) {
            SQSharedState::MarkObject(it->second.queue[i].generator, chain);
            if(it->second.queue[i].has_callback) {
                SQSharedState::MarkObject(it->second.queue[i].callback, chain);
            }
        }
    }
}
#endif

static bool str2num(const SQChar *s,SQObjectPtr &res,SQInteger base)
{
    SQChar *end;
    const SQChar *e = s;
    bool iseintbase = base > 13; //to fix error converting hexadecimals with e like 56f0791e
    bool isfloat = false;
    SQChar c;
    while((c = *e) != _SC('\0'))
    {
        if (c == _SC('.') || (!iseintbase && (c == _SC('E') || c == _SC('e')))) { //e and E is for scientific notation
            isfloat = true;
            break;
        }
        e++;
    }
    if(isfloat){
        SQFloat r = SQFloat(scstrtod(s,&end));
        if(s == end) return false;
        res = r;
    }
    else{
        SQInteger r = SQInteger(scstrtol(s,&end,(int)base));
        if(s == end) return false;
        res = r;
    }
    return true;
}

static SQInteger base_dummy(HSQUIRRELVM SQ_UNUSED_ARG(v))
{
    return 0;
}

#ifndef NO_GARBAGE_COLLECTOR
static SQInteger base_collectgarbage(HSQUIRRELVM v)
{
    sq_pushinteger(v, sq_collectgarbage(v));
    return 1;
}
static SQInteger base_resurectureachable(HSQUIRRELVM v)
{
    sq_resurrectunreachable(v);
    return 1;
}
#endif

static SQInteger base_getroottable(HSQUIRRELVM v)
{
    v->Push(v->_roottable);
    return 1;
}

static SQInteger base_getconsttable(HSQUIRRELVM v)
{
    v->Push(_ss(v)->_consts);
    return 1;
}


static SQInteger base_setroottable(HSQUIRRELVM v)
{
    SQObjectPtr o = v->_roottable;
    if(SQ_FAILED(sq_setroottable(v))) return SQ_ERROR;
    v->Push(o);
    return 1;
}

static SQInteger base_setconsttable(HSQUIRRELVM v)
{
    SQObjectPtr o = _ss(v)->_consts;
    if(SQ_FAILED(sq_setconsttable(v))) return SQ_ERROR;
    v->Push(o);
    return 1;
}

static SQInteger base_seterrorhandler(HSQUIRRELVM v)
{
    sq_seterrorhandler(v);
    return 0;
}

static SQInteger base_setdebughook(HSQUIRRELVM v)
{
    sq_setdebughook(v);
    return 0;
}

static SQInteger base_enabledebuginfo(HSQUIRRELVM v)
{
    SQObjectPtr &o=stack_get(v,2);

    sq_enabledebuginfo(v,SQVM::IsFalse(o)?SQFalse:SQTrue);
    return 0;
}

static SQInteger __getcallstackinfos(HSQUIRRELVM v,SQInteger level)
{
    SQStackInfos si;
    SQInteger seq = 0;
    const SQChar *name = NULL;

    if (SQ_SUCCEEDED(sq_stackinfos(v, level, &si)))
    {
        const SQChar *fn = _SC("unknown");
        const SQChar *src = _SC("unknown");
        if(si.funcname)fn = si.funcname;
        if(si.source)src = si.source;
        sq_newtable(v);
        sq_pushstring(v, _SC("func"), -1);
        sq_pushstring(v, fn, -1);
        sq_newslot(v, -3, SQFalse);
        sq_pushstring(v, _SC("src"), -1);
        sq_pushstring(v, src, -1);
        sq_newslot(v, -3, SQFalse);
        sq_pushstring(v, _SC("line"), -1);
        sq_pushinteger(v, si.line);
        sq_newslot(v, -3, SQFalse);
        sq_pushstring(v, _SC("locals"), -1);
        sq_newtable(v);
        seq=0;
        while ((name = sq_getlocal(v, level, seq))) {
            sq_pushstring(v, name, -1);
            sq_push(v, -2);
            sq_newslot(v, -4, SQFalse);
            sq_pop(v, 1);
            seq++;
        }
        sq_newslot(v, -3, SQFalse);
        return 1;
    }

    return 0;
}
static SQInteger base_getstackinfos(HSQUIRRELVM v)
{
    SQInteger level;
    sq_getinteger(v, -1, &level);
    return __getcallstackinfos(v,level);
}

static SQInteger base_assert(HSQUIRRELVM v)
{
    if(SQVM::IsFalse(stack_get(v,2))){
        SQInteger top = sq_gettop(v);
        if (top>2 && SQ_SUCCEEDED(sq_tostring(v,3))) {
            const SQChar *str = 0;
            if (SQ_SUCCEEDED(sq_getstring(v,-1,&str))) {
                return sq_throwerror(v, str);
            }
        }
        return sq_throwerror(v, _SC("assertion failed"));
    }
    return 0;
}

SQFUNCTION sq_native_base_assert() { return base_assert; }

// The argument mask checks the caller before bindenv installs the receiver.
// Check the actual object before using the array or string representation.
static SQInteger get_slice_params(HSQUIRRELVM v,SQInteger &sidx,SQInteger &eidx,SQObjectPtr &o,SQObjectType expected)
{
    SQInteger top = sq_gettop(v);
    sidx=0;
    eidx=0;
    o=stack_get(v,1);
    if(sq_type(o) != expected) return sq_throwerror(v, _SC("invalid slice receiver"));
    if(top>1){
        SQObjectPtr &start=stack_get(v,2);
        if(sq_type(start)!=OT_NULL && sq_isnumeric(start)){
            sidx=tointeger(start);
        }
    }
    if(top>2){
        SQObjectPtr &end=stack_get(v,3);
        if(sq_isnumeric(end)){
            eidx=tointeger(end);
        }
    }
    else {
        eidx = sq_getsize(v,1);
    }
    return 1;
}

static SQInteger base_print(HSQUIRRELVM v)
{
    const SQChar *str;
    if(SQ_SUCCEEDED(sq_tostring(v,2)))
    {
        if(SQ_SUCCEEDED(sq_getstring(v,-1,&str))) {
            if(_ss(v)->_printfunc) _ss(v)->_printfunc(v,_SC("%s"),str);
            return 0;
        }
    }
    return SQ_ERROR;
}

static SQInteger base_error(HSQUIRRELVM v)
{
    const SQChar *str;
    if(SQ_SUCCEEDED(sq_tostring(v,2)))
    {
        if(SQ_SUCCEEDED(sq_getstring(v,-1,&str))) {
            if(_ss(v)->_errorfunc) _ss(v)->_errorfunc(v,_SC("%s"),str);
            return 0;
        }
    }
    return SQ_ERROR;
}

static SQInteger base_compilestring(HSQUIRRELVM v)
{
    SQInteger nargs=sq_gettop(v);
    const SQChar *src=NULL,*name=_SC("unnamedbuffer");
    SQInteger size;
    sq_getstring(v,2,&src);
    size=sq_getsize(v,2);
    if(nargs>2){
        sq_getstring(v,3,&name);
    }
    if(SQ_SUCCEEDED(sq_compilebuffer(v,src,size,name,SQFalse)))
        return 1;
    else
        return SQ_ERROR;
}

static SQInteger base_newthread(HSQUIRRELVM v)
{
    SQObjectPtr &func = stack_get(v,2);
    SQInteger stksize = (_closure(func)->_function->_stacksize << 1) +2;
    HSQUIRRELVM newv = sq_newthread(v, (stksize < MIN_STACK_OVERHEAD + 2)? MIN_STACK_OVERHEAD + 2 : stksize);
    sq_move(newv,v,-2);
    return 1;
}

static SQInteger base_suspend(HSQUIRRELVM v)
{
    return sq_suspendvm(v);
}

static SQInteger base_array(HSQUIRRELVM v)
{
    SQArray *a;
    SQObject &size = stack_get(v,2);
    SQInteger sz = tointeger(size);
    if(sz < 0 || (SQUnsignedInteger)sz > (SQUnsignedInteger)INT_MAX / sizeof(SQObjectPtr)) {
        return sq_throwerror(v, _SC("invalid array size"));
    }
    if(sq_gettop(v) > 2) {
        a = SQArray::Create(_ss(v),0);
        a->Resize(sz,stack_get(v,3));
    }
    else {
        a = SQArray::Create(_ss(v),sz);
    }
    v->Push(a);
    return 1;
}

static SQInteger base_type(HSQUIRRELVM v)
{
    SQObjectPtr &o = stack_get(v,2);
    v->Push(SQString::Create(_ss(v),GetTypeName(o),-1));
    return 1;
}

static SQInteger base_callee(HSQUIRRELVM v)
{
    if(v->_callsstacksize > 1)
    {
        v->Push(v->_callsstack[v->_callsstacksize - 2]._closure);
        return 1;
    }
    return sq_throwerror(v,_SC("no closure in the calls stack"));
}

static SQInteger base_range(HSQUIRRELVM v)
{
    SQInteger top = sq_gettop(v);
    if(top > 4) return sq_throwerror(v, _SC("range: expected 1 to 3 arguments"));
    SQInteger start = 0, stop = 0, step = 1;
    if(top == 2) {
        sq_getinteger(v, 2, &stop);
    } else if(top == 3) {
        sq_getinteger(v, 2, &start);
        sq_getinteger(v, 3, &stop);
    } else {
        sq_getinteger(v, 2, &start);
        sq_getinteger(v, 3, &stop);
        sq_getinteger(v, 4, &step);
    }
    if(step == 0) return sq_throwerror(v, _SC("range: step must not be zero"));
    SQUnsignedInteger ucount = 0;
    if(step > 0 && start < stop) {
        SQUnsignedInteger diff = (SQUnsignedInteger)stop - (SQUnsignedInteger)start;
        ucount = (diff - 1) / (SQUnsignedInteger)step + 1;
    } else if(step < 0 && start > stop) {
        SQUnsignedInteger diff = (SQUnsignedInteger)start - (SQUnsignedInteger)stop;
        SQUnsignedInteger ustep = (SQUnsignedInteger)0 - (SQUnsignedInteger)step;
        ucount = (diff - 1) / ustep + 1;
    }
    if(ucount > (SQUnsignedInteger)INT_MAX / sizeof(SQObjectPtr)) {
        return sq_throwerror(v, _SC("range: resulting array too large"));
    }
    SQInteger count = (SQInteger)ucount;
    SQObjectPtr ret = SQArray::Create(_ss(v), count);
    SQArray *arr = _array(ret);
    SQInteger cur = start;
    for(SQInteger i = 0; i < count; ++i) {
        arr->Set(i, SQObjectPtr(cur));
        cur = (SQInteger)((SQUnsignedInteger)cur + (SQUnsignedInteger)step);
    }
    v->Push(ret);
    return 1;
}

static bool deep_copy_rec(HSQUIRRELVM v, const SQObjectPtr &src, SQObjectPtr &dst,
    std::unordered_map<const void *, SQObjectPtr> &visited, SQInteger depth)
{
    if(depth > 256) {
        v->Raise_Error(_SC("deep_copy: maximum recursion depth exceeded"));
        return false;
    }
    SQObjectType t = sq_type(src);
    if(t == OT_ARRAY) {
        SQArray *a = _array(src);
        auto it = visited.find(a);
        if(it != visited.end()) {
            dst = it->second;
            return true;
        }
        SQInteger sz = a->Size();
        SQObjectPtr out = SQArray::Create(_ss(v), sz);
        visited[a] = out;
        SQArray *oa = _array(out);
        SQObjectPtr elem, copied;
        for(SQInteger i = 0; i < sz; ++i) {
            a->Get(i, elem);
            if(!deep_copy_rec(v, elem, copied, visited, depth + 1)) return false;
            oa->Set(i, copied);
        }
        dst = out;
        return true;
    }
    if(t == OT_TABLE) {
        SQTable *tbl = _table(src);
        auto it = visited.find(tbl);
        if(it != visited.end()) {
            dst = it->second;
            return true;
        }
        SQObjectPtr out = SQTable::Create(_ss(v), tbl->CountUsed());
        SQTable *ot = _table(out);
        if(tbl->_delegate) ot->SetDelegate(tbl->_delegate);
        visited[tbl] = out;
        SQObjectPtr itr, key, val, ck, cv;
        SQInteger nitr;
        while((nitr = tbl->Next(false, itr, key, val)) != -1) {
            itr = (SQInteger)nitr;
            if(!deep_copy_rec(v, key, ck, visited, depth + 1)) return false;
            if(!deep_copy_rec(v, val, cv, visited, depth + 1)) return false;
            ot->NewSlot(ck, cv);
        }
        dst = out;
        return true;
    }
    if(t == OT_INSTANCE) {
        SQObjectPtr cloned;
        if(v->Clone(src, cloned)) {
            dst = cloned;
            return true;
        }
        dst = src;
        return true;
    }
    dst = src;
    return true;
}

static SQInteger base_deep_copy(HSQUIRRELVM v)
{
    std::unordered_map<const void *, SQObjectPtr> visited;
    SQObjectPtr out;
    if(!deep_copy_rec(v, stack_get(v, 2), out, visited, 0)) {
        return SQ_ERROR;
    }
    v->Push(out);
    return 1;
}

static const SQRegFunction base_funcs[]={
    //generic
    {_SC("seterrorhandler"),base_seterrorhandler,2, NULL},
    {_SC("setdebughook"),base_setdebughook,2, NULL},
    {_SC("enabledebuginfo"),base_enabledebuginfo,2, NULL},
    {_SC("getstackinfos"),base_getstackinfos,2, _SC(".n")},
    {_SC("getroottable"),base_getroottable,1, NULL},
    {_SC("setroottable"),base_setroottable,2, NULL},
    {_SC("getconsttable"),base_getconsttable,1, NULL},
    {_SC("setconsttable"),base_setconsttable,2, NULL},
    {_SC("assert"),base_assert,-2, NULL},
    {_SC("print"),base_print,2, NULL},
    {_SC("error"),base_error,2, NULL},
    {_SC("compilestring"),base_compilestring,-2, _SC(".ss")},
    {_SC("newthread"),base_newthread,2, _SC(".c")},
    {_SC("suspend"),base_suspend,-1, NULL},
    {_SC("array"),base_array,-2, _SC(".n")},
    {_SC("range"),base_range,-2, _SC(".nnn")},
    {_SC("deep_copy"),base_deep_copy,2, NULL},
    {_SC("type"),base_type,2, NULL},
    {_SC("callee"),base_callee,0,NULL},
    {_SC("dummy"),base_dummy,0,NULL},
#ifndef NO_GARBAGE_COLLECTOR
    {_SC("collectgarbage"),base_collectgarbage,0, NULL},
    {_SC("resurrectunreachable"),base_resurectureachable,0, NULL},
#endif
    {NULL,(SQFUNCTION)0,0,NULL}
};

void sq_base_register(HSQUIRRELVM v)
{
    SQInteger i=0;
    sq_pushroottable(v);
    while(base_funcs[i].name!=0) {
        sq_pushstring(v,base_funcs[i].name,-1);
        sq_newclosure(v,base_funcs[i].f,0);
        sq_setnativeclosurename(v,-1,base_funcs[i].name);
        sq_setparamscheck(v,base_funcs[i].nparamscheck,base_funcs[i].typemask);
        sq_newslot(v,-3, SQFalse);
        i++;
    }

    sq_pushstring(v,_SC("_versionnumber_"),-1);
    sq_pushinteger(v,SQUIRREL_VERSION_NUMBER);
    sq_newslot(v,-3, SQFalse);
    sq_pushstring(v,_SC("_version_"),-1);
    sq_pushstring(v,SQUIRREL_VERSION,-1);
    sq_newslot(v,-3, SQFalse);
    sq_pushstring(v,_SC("_charsize_"),-1);
    sq_pushinteger(v,sizeof(SQChar));
    sq_newslot(v,-3, SQFalse);
    sq_pushstring(v,_SC("_intsize_"),-1);
    sq_pushinteger(v,sizeof(SQInteger));
    sq_newslot(v,-3, SQFalse);
    sq_pushstring(v,_SC("_floatsize_"),-1);
    sq_pushinteger(v,sizeof(SQFloat));
    sq_newslot(v,-3, SQFalse);
    sq_pop(v,1);
}

static SQInteger default_delegate_len(HSQUIRRELVM v)
{
    v->Push(SQInteger(sq_getsize(v,1)));
    return 1;
}

static SQInteger default_delegate_tofloat(HSQUIRRELVM v)
{
    SQObjectPtr &o=stack_get(v,1);
    switch(sq_type(o)){
    case OT_STRING:{
        SQObjectPtr res;
        if(str2num(_stringval(o),res,10)){
            v->Push(SQObjectPtr(tofloat(res)));
            break;
        }}
        return sq_throwerror(v, _SC("cannot convert the string"));
        break;
    case OT_INTEGER:case OT_FLOAT:
        v->Push(SQObjectPtr(tofloat(o)));
        break;
    case OT_BOOL:
        v->Push(SQObjectPtr((SQFloat)(_integer(o)?1:0)));
        break;
    default:
        v->PushNull();
        break;
    }
    return 1;
}

SQFUNCTION sq_native_number_tofloat() { return default_delegate_tofloat; }

static SQInteger default_delegate_tointeger(HSQUIRRELVM v);
SQFUNCTION sq_native_number_tointeger() { return default_delegate_tointeger; }

static SQInteger default_delegate_tointeger(HSQUIRRELVM v)
{
    SQObjectPtr &o=stack_get(v,1);
    SQInteger base = 10;
    if(sq_gettop(v) > 1) {
        sq_getinteger(v,2,&base);
    }
    switch(sq_type(o)){
    case OT_STRING:{
        SQObjectPtr res;
        if(str2num(_stringval(o),res,base)){
            v->Push(SQObjectPtr(tointeger(res)));
            break;
        }}
        return sq_throwerror(v, _SC("cannot convert the string"));
        break;
    case OT_INTEGER:case OT_FLOAT:
        v->Push(SQObjectPtr(tointeger(o)));
        break;
    case OT_BOOL:
        v->Push(SQObjectPtr(_integer(o)?(SQInteger)1:(SQInteger)0));
        break;
    default:
        v->PushNull();
        break;
    }
    return 1;
}

static SQInteger default_delegate_tostring(HSQUIRRELVM v)
{
    if(SQ_FAILED(sq_tostring(v,1)))
        return SQ_ERROR;
    return 1;
}

bool sq_nativeclosure_is_default_tostring(SQNativeClosure *nclosure)
{
    return nclosure && nclosure->_builtin == SQBuiltin::ToString;
}

static SQInteger obj_delegate_weakref(HSQUIRRELVM v)
{
    sq_weakref(v,1);
    return 1;
}

static SQInteger obj_clear(HSQUIRRELVM v)
{
    return SQ_SUCCEEDED(sq_clear(v,-1)) ? 1 : SQ_ERROR;
}


static SQInteger number_delegate_tochar(HSQUIRRELVM v)
{
    SQObject &o=stack_get(v,1);
    SQChar c = (SQChar)tointeger(o);
    v->Push(SQString::Create(_ss(v),(const SQChar *)&c,1));
    return 1;
}

bool sq_native_number_matches(SQNativeClosure *callee, SQFUNCTION expected)
{
    // A bound native closure replaces the numeric receiver before executing.
    return !callee->_env && !callee->_leaf && !callee->_noutervalues &&
        callee->_function == expected && callee->_nparamscheck == 1 &&
        callee->_typecheck.size() == 1 && callee->_typecheck[0] == (_RT_INTEGER | _RT_FLOAT | _RT_BOOL);
}

SQFUNCTION sq_native_number_tochar() { return number_delegate_tochar; }

/////////////////////////////////////////////////////////////////
//TABLE DEFAULT DELEGATE

static SQInteger table_rawdelete(HSQUIRRELVM v)
{
    if(SQ_FAILED(sq_rawdeleteslot(v,1,SQTrue)))
        return SQ_ERROR;
    return 1;
}


static SQInteger container_rawexists(HSQUIRRELVM v)
{
    if(SQ_SUCCEEDED(sq_rawget(v,-2))) {
        sq_pushbool(v,SQTrue);
        return 1;
    }
    sq_pushbool(v,SQFalse);
    return 1;
}

static SQInteger container_rawset(HSQUIRRELVM v)
{
    return SQ_SUCCEEDED(sq_rawset(v,-3)) ? 1 : SQ_ERROR;
}


static SQInteger container_rawget(HSQUIRRELVM v)
{
    return SQ_SUCCEEDED(sq_rawget(v,-2))?1:SQ_ERROR;
}

static SQInteger table_setdelegate(HSQUIRRELVM v)
{
    if(SQ_FAILED(sq_setdelegate(v,-2)))
        return SQ_ERROR;
    sq_push(v,-1); // -1 because sq_setdelegate pops 1
    return 1;
}

static SQInteger table_getdelegate(HSQUIRRELVM v)
{
    return SQ_SUCCEEDED(sq_getdelegate(v,-1))?1:SQ_ERROR;
}

static SQInteger table_filter(HSQUIRRELVM v)
{
    SQObjectPtr o = stack_get(v,1);
    SQTable *tbl = _table(o);
    SQObjectPtr ret = SQTable::Create(_ss(v),0);

    SQObjectPtr itr, key, val;
    SQInteger nitr;
    while((nitr = tbl->Next(false, itr, key, val)) != -1) {
        itr = (SQInteger)nitr;

        v->Push(o);
        v->Push(key);
        v->Push(val);
        if(SQ_FAILED(sq_call(v,3,SQTrue,SQFalse))) {
            return SQ_ERROR;
        }
        if(!SQVM::IsFalse(v->GetUp(-1))) {
            _table(ret)->NewSlot(key, val);
        }
        v->Pop();
    }

    v->Push(ret);
    return 1;
}

static SQInteger table_map(HSQUIRRELVM v)
{
	SQObjectPtr o = stack_get(v, 1);
	SQTable *tbl = _table(o);
	SQInteger nitr, n = 0;
	SQInteger nitems = tbl->CountUsed();
	SQObjectPtr ret = SQArray::Create(_ss(v), nitems);
	SQObjectPtr itr, key, val;
	while ((nitr = tbl->Next(false, itr, key, val)) != -1) {
		itr = (SQInteger)nitr;

		v->Push(o);
		v->Push(key);
		v->Push(val);
		if (SQ_FAILED(sq_call(v, 3, SQTrue, SQFalse))) {
			return SQ_ERROR;
		}
		_array(ret)->Set(n, v->GetUp(-1));
		v->Pop();
		n++;
	}

	v->Push(ret);
	return 1;
}

#define TABLE_TO_ARRAY_FUNC(_funcname_,_valname_) static SQInteger _funcname_(HSQUIRRELVM v) \
{ \
	SQObject &o = stack_get(v, 1); \
	SQTable *t = _table(o); \
	SQObjectPtr itr, key, val; \
	SQObjectPtr _null; \
	SQInteger nitr, n = 0; \
	SQInteger nitems = t->CountUsed(); \
	SQArray *a = SQArray::Create(_ss(v), nitems); \
	a->Resize(nitems, _null); \
	if (nitems) { \
		while ((nitr = t->Next(false, itr, key, val)) != -1) { \
			itr = (SQInteger)nitr; \
			a->Set(n, _valname_); \
			n++; \
		} \
	} \
	v->Push(a); \
	return 1; \
}

TABLE_TO_ARRAY_FUNC(table_keys, key)
TABLE_TO_ARRAY_FUNC(table_values, val)

static SQInteger table_get(HSQUIRRELVM v)
{
    SQTable *t = _table(stack_get(v, 1));
    SQObjectPtr &key = stack_get(v, 2);
    SQObjectPtr val;
    if(t->Get(key, val)) {
        v->Push(val);
        return 1;
    }
    if(sq_gettop(v) >= 3) {
        sq_push(v, 3);
    } else {
        v->PushNull();
    }
    return 1;
}

static SQInteger table_update(HSQUIRRELVM v)
{
    SQTable *dst = _table(stack_get(v, 1));
    SQInteger top = sq_gettop(v);
    for(SQInteger i = 2; i <= top; ++i) {
        SQObjectPtr &arg = stack_get(v, i);
        if(sq_type(arg) != OT_TABLE) {
            return sq_throwerror(v, _SC("update: table expected"));
        }
        SQTable *src = _table(arg);
        SQObjectPtr itr, key, val;
        SQInteger nitr;
        while((nitr = src->Next(false, itr, key, val)) != -1) {
            itr = (SQInteger)nitr;
            dst->NewSlot(key, val);
        }
    }
    sq_push(v, 1);
    return 1;
}

static SQInteger table_merge(HSQUIRRELVM v)
{
    SQTable *self = _table(stack_get(v, 1));
    SQObjectPtr ret = SQTable::Create(_ss(v), self->CountUsed());
    SQTable *dst = _table(ret);
    SQInteger top = sq_gettop(v);
    for(SQInteger i = 1; i <= top; ++i) {
        SQObjectPtr &arg = stack_get(v, i);
        if(sq_type(arg) != OT_TABLE) {
            return sq_throwerror(v, _SC("merge: table expected"));
        }
        SQTable *src = _table(arg);
        SQObjectPtr itr, key, val;
        SQInteger nitr;
        while((nitr = src->Next(false, itr, key, val)) != -1) {
            itr = (SQInteger)nitr;
            dst->NewSlot(key, val);
        }
    }
    v->Push(ret);
    return 1;
}

static SQInteger table_entries(HSQUIRRELVM v)
{
    SQTable *t = _table(stack_get(v, 1));
    SQInteger nitems = t->CountUsed();
    SQObjectPtr ret = SQArray::Create(_ss(v), nitems);
    SQArray *arr = _array(ret);
    SQObjectPtr itr, key, val;
    SQInteger nitr, n = 0;
    while((nitr = t->Next(false, itr, key, val)) != -1) {
        itr = (SQInteger)nitr;
        SQObjectPtr pair = SQArray::Create(_ss(v), 2);
        _array(pair)->Set(0, key);
        _array(pair)->Set(1, val);
        arr->Set(n++, pair);
    }
    v->Push(ret);
    return 1;
}


const SQRegFunction SQSharedState::_table_default_delegate_funcz[]={
    {_SC("len"),default_delegate_len,1, _SC("t")},
    {_SC("rawget"),container_rawget,2, _SC("t")},
    {_SC("rawset"),container_rawset,3, _SC("t")},
    {_SC("rawdelete"),table_rawdelete,2, _SC("t")},
    {_SC("rawin"),container_rawexists,2, _SC("t")},
    {_SC("weakref"),obj_delegate_weakref,1, NULL },
    {_SC("tostring"),default_delegate_tostring,1, _SC(".")},
    {_SC("clear"),obj_clear,1, _SC(".")},
    {_SC("setdelegate"),table_setdelegate,2, _SC(".t|o")},
    {_SC("getdelegate"),table_getdelegate,1, _SC(".")},
    {_SC("filter"),table_filter,2, _SC("tc")},
	{_SC("map"),table_map,2, _SC("tc") },
	{_SC("keys"),table_keys,1, _SC("t") },
	{_SC("values"),table_values,1, _SC("t") },
    {_SC("entries"),table_entries,1, _SC("t")},
    {_SC("get"),table_get,-2, _SC("t")},
    {_SC("update"),table_update,-2, _SC("tt")},
    {_SC("merge"),table_merge,-1, _SC("tt")},
    {NULL,(SQFUNCTION)0,0,NULL}
};

//ARRAY DEFAULT DELEGATE///////////////////////////////////////

static SQInteger array_append(HSQUIRRELVM v)
{
    if(sq_type(stack_get(v,1)) != OT_ARRAY) return sq_throwerror(v, _SC("array expected"));
    _array(stack_get(v,1))->Append(v->GetUp(-1));
    v->Pop();
    return 1;
}

bool sq_nativeclosure_is_array_append(SQNativeClosure *nclosure)
{
    return nclosure && nclosure->_builtin == SQBuiltin::Append;
}

bool sq_nativeclosure_is_base_array(SQNativeClosure *nclosure)
{
    return nclosure && nclosure->_function == base_array;
}

static SQInteger array_extend(HSQUIRRELVM v)
{
    _array(stack_get(v,1))->Extend(_array(stack_get(v,2)));
    sq_pop(v,1);
    return 1;
}

static SQInteger array_reverse(HSQUIRRELVM v)
{
    return SQ_SUCCEEDED(sq_arrayreverse(v,-1)) ? 1 : SQ_ERROR;
}

static SQInteger array_pop(HSQUIRRELVM v)
{
    return SQ_SUCCEEDED(sq_arraypop(v,1,SQTrue))?1:SQ_ERROR;
}

static SQInteger array_top(HSQUIRRELVM v)
{
    SQObject &o=stack_get(v,1);
    if(_array(o)->Size()>0){
        v->Push(_array(o)->Top());
        return 1;
    }
    else return sq_throwerror(v,_SC("top() on a empty array"));
}

static SQInteger array_insert(HSQUIRRELVM v)
{
    SQObject &o=stack_get(v,1);
    SQObject &idx=stack_get(v,2);
    SQObject &val=stack_get(v,3);
    if(!_array(o)->Insert(tointeger(idx),val))
        return sq_throwerror(v,_SC("index out of range"));
    sq_pop(v,2);
    return 1;
}

static SQInteger array_remove(HSQUIRRELVM v)
{
    SQObject &o = stack_get(v, 1);
    SQObject &idx = stack_get(v, 2);
    if(!sq_isnumeric(idx)) return sq_throwerror(v, _SC("wrong type"));
    SQObjectPtr val;
    if(_array(o)->Get(tointeger(idx), val)) {
        _array(o)->Remove(tointeger(idx));
        v->Push(val);
        return 1;
    }
    return sq_throwerror(v, _SC("idx out of range"));
}

static SQInteger array_resize(HSQUIRRELVM v)
{
    SQObject &o = stack_get(v, 1);
    SQObject &nsize = stack_get(v, 2);
    SQObjectPtr fill;
    if(sq_isnumeric(nsize)) {
        SQInteger sz = tointeger(nsize);
        if (sz<0 || (SQUnsignedInteger)sz > (SQUnsignedInteger)INT_MAX / sizeof(SQObjectPtr))
          return sq_throwerror(v, _SC("resizing to invalid length"));

        if(sq_gettop(v) > 2)
            fill = stack_get(v, 3);
        _array(o)->Resize(sz,fill);
        sq_settop(v, 1);
        return 1;
    }
    return sq_throwerror(v, _SC("size must be a number"));
}

static SQInteger __map_array(SQArray *dest,SQArray *src,HSQUIRRELVM v) {
    SQObjectPtr temp;
    SQInteger size = src->Size();
    SQObjectPtr closure = stack_get(v, 2);
    v->Push(closure);

    SQInteger nArgs = 0;
    if(sq_type(closure) == OT_CLOSURE) {
        nArgs = _closure(closure)->_function->_nparameters;
    }
    else if (sq_type(closure) == OT_NATIVECLOSURE) {
        SQInteger nParamsCheck = _nativeclosure(closure)->_nparamscheck;
        if (nParamsCheck > 0)
            nArgs = nParamsCheck;
        else // push all params when there is no check or only minimal count set
            nArgs = 4;
    }

    for(SQInteger n = 0; n < size; n++) {
        src->Get(n,temp);
        v->Push(src);
        v->Push(temp);
        if (nArgs >= 3)
            v->Push(SQObjectPtr(n));
        if (nArgs >= 4)
            v->Push(src);
        if(SQ_FAILED(sq_call(v,nArgs,SQTrue,SQFalse))) {
            return SQ_ERROR;
        }
        dest->Set(n,v->GetUp(-1));
        v->Pop();
    }
    v->Pop();
    return 0;
}

static SQInteger array_map(HSQUIRRELVM v)
{
    SQObject &o = stack_get(v,1);
    SQInteger size = _array(o)->Size();
    SQObjectPtr ret = SQArray::Create(_ss(v),size);
    if(SQ_FAILED(__map_array(_array(ret),_array(o),v)))
        return SQ_ERROR;
    v->Push(ret);
    return 1;
}

static SQInteger array_apply(HSQUIRRELVM v)
{
    SQObject &o = stack_get(v,1);
    if(SQ_FAILED(__map_array(_array(o),_array(o),v)))
        return SQ_ERROR;
    sq_pop(v,1);
    return 1;
}

static SQInteger array_reduce(HSQUIRRELVM v)
{
    SQObjectPtr o = stack_get(v,1);
    SQArray *a = _array(o);
    SQInteger size = a->Size();
    SQObjectPtr res;
    SQInteger iterStart;
    if (sq_gettop(v)>2) {
        res = stack_get(v,3);
        iterStart = 0;
    } else if (size==0) {
        return 0;
    } else {
        a->Get(0,res);
        iterStart = 1;
    }
    if (size > iterStart) {
        SQObjectPtr other;
        v->Push(stack_get(v,2));
        for (SQInteger n = iterStart; n < size; n++) {
            a->Get(n,other);
            v->Push(o);
            v->Push(res);
            v->Push(other);
            if(SQ_FAILED(sq_call(v,3,SQTrue,SQFalse))) {
                return SQ_ERROR;
            }
            res = v->GetUp(-1);
            v->Pop();
        }
        v->Pop();
    }
    v->Push(res);
    return 1;
}

static SQInteger array_filter(HSQUIRRELVM v)
{
    SQObjectPtr o = stack_get(v,1);
    SQArray *a = _array(o);
    SQObjectPtr ret = SQArray::Create(_ss(v),0);
    SQInteger size = a->Size();
    SQObjectPtr val;
    for(SQInteger n = 0; n < size; n++) {
        a->Get(n,val);
        v->Push(o);
        v->Push(n);
        v->Push(val);
        if(SQ_FAILED(sq_call(v,3,SQTrue,SQFalse))) {
            return SQ_ERROR;
        }
        if(!SQVM::IsFalse(v->GetUp(-1))) {
            _array(ret)->Append(val);
        }
        v->Pop();
    }
    v->Push(ret);
    return 1;
}

static SQInteger array_find(HSQUIRRELVM v)
{
    SQObject &o = stack_get(v,1);
    SQObjectPtr &val = stack_get(v,2);
    SQArray *a = _array(o);
    SQInteger size = a->Size();
    SQObjectPtr temp;
    for(SQInteger n = 0; n < size; n++) {
        bool res = false;
        a->Get(n,temp);
        if(SQVM::IsEqual(temp,val,res) && res) {
            v->Push(n);
            return 1;
        }
    }
    return 0;
}


static bool _sort_compare(HSQUIRRELVM v, SQArray *arr, SQObjectPtr &a, SQObjectPtr &b, SQInteger func, SQInteger &ret)
{
    if(func < 0) {
        SQObjectPtr a_copy = a;
        SQObjectPtr b_copy = b;
        SQObjectPtr *values = arr->_values._vals;
        const SQUnsignedInteger size = arr->_values.size();
        if(!v->ObjCmp(a_copy, b_copy, ret)) return false;
        if(size != arr->_values.size() || values != arr->_values._vals) {
            v->Raise_Error(_SC("array resized during sort operation"));
            return false;
        }
        return true;
    }

    // Stage the callback directly in the same owning VM slots used by sq_call.
    const SQInteger top = sq_gettop(v);
    v->_stack[v->_top++] = stack_get(v, func);
    v->_stack[v->_top++] = v->_roottable;
    v->_stack[v->_top++] = a;
    v->_stack[v->_top++] = b;
    SQObjectPtr *values = arr->_values._vals;
    const SQUnsignedInteger size = arr->_values.size();
    if(SQ_FAILED(sq_call(v, 3, SQTrue, SQFalse))) {
        if(!sq_isstring(v->_lasterror)) v->Raise_Error(_SC("compare func failed"));
        return false;
    }
    const SQObjectPtr &result = v->_stack[v->_top - 1];
    if(sq_type(result) == OT_INTEGER) ret = _integer(result);
    else if(SQ_FAILED(sq_getinteger(v, -1, &ret))) {
        v->Raise_Error(_SC("numeric value expected as return value of the compare function"));
        return false;
    }
    if(size != arr->_values.size() || values != arr->_values._vals) {
        v->Raise_Error(_SC("array resized during sort operation"));
        return false;
    }
    // A normal comparator returns with just its closure and result on the stack.
    if(v->_top - v->_stackbase == top + 2) v->Pop(2);
    else sq_settop(v, top);
    return true;
}

static bool _hsort_sift_down(HSQUIRRELVM v,SQArray *arr, SQInteger root, SQInteger bottom, SQInteger func)
{
    SQInteger maxChild;
    SQInteger done = 0;
    SQInteger ret;
    SQInteger root2;
    while (((root2 = root * 2) <= bottom) && (!done))
    {
        if (root2 == bottom) {
            maxChild = root2;
        }
        else {
            if(!_sort_compare(v,arr,arr->_values[root2],arr->_values[root2 + 1],func,ret))
                return false;
            if (ret > 0) {
                maxChild = root2;
            }
            else {
                maxChild = root2 + 1;
            }
        }

        if(!_sort_compare(v,arr,arr->_values[root],arr->_values[maxChild],func,ret))
            return false;
        if (ret < 0) {
            if (root == maxChild) {
                v->Raise_Error(_SC("inconsistent compare function"));
                return false; // We'd be swapping ourselve. The compare function is incorrect
            }

            _Swap(arr->_values[root],arr->_values[maxChild]);
            root = maxChild;
        }
        else {
            done = 1;
        }
    }
    return true;
}

static bool _hsort(HSQUIRRELVM v,SQObjectPtr &arr, SQInteger SQ_UNUSED_ARG(l), SQInteger SQ_UNUSED_ARG(r),SQInteger func)
{
    SQArray *a = _array(arr);
    SQInteger i;
    SQInteger array_size = a->Size();
    for (i = (array_size / 2); i >= 0; i--) {
        if(!_hsort_sift_down(v,a, i, array_size - 1,func)) return false;
    }

    for (i = array_size-1; i >= 1; i--)
    {
        _Swap(a->_values[0],a->_values[i]);
        if(!_hsort_sift_down(v,a, 0, i-1,func)) return false;
    }
    return true;
}

static SQInteger array_sort(HSQUIRRELVM v)
{
    SQInteger func = -1;
    SQObjectPtr &o = stack_get(v,1);
    if(_array(o)->Size() > 1) {
        if(sq_gettop(v) == 2) func = 2;
        if(!_hsort(v, o, 0, _array(o)->Size()-1, func))
            return SQ_ERROR;

    }
    sq_settop(v,1);
    return 1;
}

static SQInteger array_slice(HSQUIRRELVM v)
{
    SQInteger sidx,eidx;
    SQObjectPtr o;
    if(get_slice_params(v,sidx,eidx,o,OT_ARRAY)==-1)return -1;
    SQInteger alen = _array(o)->Size();
    if(sidx < 0)sidx = alen + sidx;
    if(eidx < 0)eidx = alen + eidx;
    if(eidx < sidx)return sq_throwerror(v,_SC("wrong indexes"));
    if(eidx > alen || sidx < 0)return sq_throwerror(v, _SC("slice out of range"));
    SQArray *arr=SQArray::Create(_ss(v),eidx-sidx);
    SQObjectPtr t;
    SQInteger count=0;
    for(SQInteger i=sidx;i<eidx;i++){
        _array(o)->Get(i,t);
        arr->Set(count++,t);
    }
    v->Push(arr);
    return 1;

}

static SQInteger array_contains(HSQUIRRELVM v)
{
    SQArray *a = _array(stack_get(v, 1));
    SQObjectPtr &val = stack_get(v, 2);
    SQInteger size = a->Size();
    SQObjectPtr temp;
    for(SQInteger n = 0; n < size; n++) {
        bool res = false;
        a->Get(n, temp);
        if(SQVM::IsEqual(temp, val, res) && res) {
            sq_pushbool(v, SQTrue);
            return 1;
        }
    }
    sq_pushbool(v, SQFalse);
    return 1;
}

static SQInteger array_join(HSQUIRRELVM v)
{
    SQArray *a = _array(stack_get(v, 1));
    const SQChar *sep = _SC(",");
    SQInteger sep_len = 1;
    if(sq_gettop(v) > 1) {
        sq_getstringandsize(v, 2, &sep, &sep_len);
    }
    SQInteger size = a->Size();
    if(size == 0) {
        v->Push(_ss(v)->GetEmptyString());
        return 1;
    }
    SQInteger total_len = sep_len * (size - 1);
    bool all_str_or_null = true;
    for(SQInteger i = 0; i < size; ++i) {
        const SQObjectPtr &elem = a->_values[i];
        SQObjectType t = sq_type(elem);
        if(t == OT_STRING) {
            total_len += _string(elem)->_len;
        } else if(t != OT_NULL) {
            all_str_or_null = false;
            break;
        }
    }
    if(all_str_or_null) {
        if(total_len == 0) {
            v->Push(_ss(v)->GetEmptyString());
            return 1;
        }
        SQString *res = SQString::CreateUninterned(_ss(v), total_len, total_len);
        SQChar *dst = res->_val;
        for(SQInteger i = 0; i < size; ++i) {
            if(i > 0 && sep_len > 0) {
                memcpy(dst, sep, sq_rsl(sep_len));
                dst += sep_len;
            }
            const SQObjectPtr &elem = a->_values[i];
            if(sq_type(elem) == OT_STRING) {
                SQInteger elen = _string(elem)->_len;
                if(elen > 0) {
                    memcpy(dst, _stringval(elem), sq_rsl(elen));
                    dst += elen;
                }
            }
        }
        v->Push(res);
        return 1;
    }
    std::basic_string<SQChar> out;
    SQObjectPtr temp, str_obj;
    for(SQInteger i = 0; i < size; ++i) {
        if(i > 0 && sep_len > 0) out.append(sep, (size_t)sep_len);
        a->Get(i, temp);
        SQObjectType t = sq_type(temp);
        if(t == OT_NULL) continue;
        if(t == OT_STRING) {
            out.append(_stringval(temp), (size_t)_string(temp)->_len);
        } else {
            if(!v->ToString(temp, str_obj)) return SQ_ERROR;
            out.append(_stringval(str_obj), (size_t)_string(str_obj)->_len);
        }
    }
    SQInteger out_len = (SQInteger)out.size();
    if(out_len == 0) {
        v->Push(_ss(v)->GetEmptyString());
        return 1;
    }
    SQString *res = SQString::CreateUninterned(_ss(v), out_len, out_len);
    memcpy(res->_val, out.data(), sq_rsl(out_len));
    v->Push(res);
    return 1;
}

bool sq_nativeclosure_is_array_join(SQNativeClosure *nclosure) { return nclosure && nclosure->_function == array_join; }

SQInteger sq_internal_split_single_char(HSQUIRRELVM v, const SQChar *str, SQChar sep0, SQBool skipempty)
{
    SQSharedState *ss = _ss(v);
    SQArray *arr = SQArray::Create(ss, 0);
    arr->Reserve(8);
    const SQChar *start = str;
    const SQChar *hit;
    while((hit = scstrchr(start, sep0)) != NULL) {
        SQInteger tok_len = (SQInteger)(hit - start);
        if(!skipempty || tok_len > 0) {
            if(tok_len == 0) {
                arr->Append(ss->GetEmptyString());
            } else if(tok_len == 1 && (unsigned char)start[0] < 128) {
                arr->Append(ss->GetAsciiCharString((unsigned char)start[0]));
            } else {
                SQString *tok = SQString::CreateUninterned(ss, tok_len, tok_len);
                memcpy(tok->_val, start, sq_rsl(tok_len));
                arr->Append(SQObjectPtr(tok));
            }
        }
        start = hit + 1;
    }
    if(*start != _SC('\0')) {
        SQInteger tok_len = (SQInteger)scstrlen(start);
        if(tok_len == 1 && (unsigned char)start[0] < 128) {
            arr->Append(ss->GetAsciiCharString((unsigned char)start[0]));
        } else {
            SQString *tok = SQString::CreateUninterned(ss, tok_len, tok_len);
            memcpy(tok->_val, start, sq_rsl(tok_len));
            arr->Append(SQObjectPtr(tok));
        }
    }
    v->Push(arr);
    return 1;
}

static SQInteger array_pred_impl(HSQUIRRELVM v, bool is_all)
{
    SQObjectPtr o = stack_get(v, 1);
    SQArray *a = _array(o);
    SQInteger size = a->Size();
    SQObjectPtr temp;
    if(sq_gettop(v) == 1) {
        for(SQInteger n = 0; n < size; ++n) {
            a->Get(n, temp);
            bool truthy = !SQVM::IsFalse(temp);
            if(is_all && !truthy) { sq_pushbool(v, SQFalse); return 1; }
            if(!is_all && truthy) { sq_pushbool(v, SQTrue); return 1; }
        }
        sq_pushbool(v, is_all ? SQTrue : SQFalse);
        return 1;
    }
    SQObjectPtr closure = stack_get(v, 2);
    SQInteger nArgs = 2;
    if(sq_type(closure) == OT_CLOSURE) {
        nArgs = _closure(closure)->_function->_nparameters;
    } else if(sq_type(closure) == OT_NATIVECLOSURE) {
        SQInteger nParamsCheck = _nativeclosure(closure)->_nparamscheck;
        nArgs = nParamsCheck > 0 ? nParamsCheck : 4;
    }
    if(nArgs < 2) nArgs = 2;
    v->Push(closure);
    for(SQInteger n = 0; n < size; ++n) {
        a->Get(n, temp);
        v->Push(o);
        v->Push(temp);
        if(nArgs >= 3) v->Push(SQObjectPtr(n));
        if(nArgs >= 4) v->Push(o);
        if(SQ_FAILED(sq_call(v, nArgs, SQTrue, SQFalse))) {
            return SQ_ERROR;
        }
        bool truthy = !SQVM::IsFalse(v->GetUp(-1));
        v->Pop();
        if(is_all && !truthy) { v->Pop(); sq_pushbool(v, SQFalse); return 1; }
        if(!is_all && truthy) { v->Pop(); sq_pushbool(v, SQTrue); return 1; }
    }
    v->Pop();
    sq_pushbool(v, is_all ? SQTrue : SQFalse);
    return 1;
}

static SQInteger array_any(HSQUIRRELVM v) { return array_pred_impl(v, false); }
static SQInteger array_all(HSQUIRRELVM v) { return array_pred_impl(v, true); }

static SQInteger array_sum(HSQUIRRELVM v)
{
    SQArray *a = _array(stack_get(v, 1));
    bool any_float = false;
    SQInteger acc_i = 0;
    SQFloat acc_f = 0.0;
    if(sq_gettop(v) > 1) {
        SQObjectPtr &init = stack_get(v, 2);
        if(sq_type(init) == OT_INTEGER) {
            acc_i = _integer(init);
        } else if(sq_type(init) == OT_FLOAT) {
            any_float = true;
            acc_f = _float(init);
        } else {
            return sq_throwerror(v, _SC("sum: numeric initial value required"));
        }
    }
    SQInteger size = a->Size();
    SQObjectPtr temp;
    for(SQInteger i = 0; i < size; ++i) {
        a->Get(i, temp);
        SQObjectType t = sq_type(temp);
        if(t == OT_INTEGER) {
            if(any_float) acc_f += (SQFloat)_integer(temp);
            else acc_i += _integer(temp);
        } else if(t == OT_FLOAT) {
            if(!any_float) {
                any_float = true;
                acc_f = (SQFloat)acc_i;
            }
            acc_f += _float(temp);
        } else {
            return sq_throwerror(v, _SC("sum: numeric element required"));
        }
    }
    if(any_float) sq_pushfloat(v, acc_f);
    else sq_pushinteger(v, acc_i);
    return 1;
}

static SQInteger array_unique(HSQUIRRELVM v)
{
    SQArray *a = _array(stack_get(v, 1));
    SQInteger size = a->Size();
    SQObjectPtr ret = SQArray::Create(_ss(v), 0);
    SQArray *out = _array(ret);
    SQObjectPtr temp, existing;
    for(SQInteger i = 0; i < size; ++i) {
        a->Get(i, temp);
        bool seen = false;
        SQInteger osize = out->Size();
        for(SQInteger j = 0; j < osize; ++j) {
            bool eq = false;
            out->Get(j, existing);
            if(SQVM::IsEqual(temp, existing, eq) && eq) {
                seen = true;
                break;
            }
        }
        if(!seen) out->Append(temp);
    }
    v->Push(ret);
    return 1;
}

static bool array_flatten_rec(HSQUIRRELVM v, SQArray *src, SQArray *dst, SQInteger depth, SQInteger level)
{
    if(level > 256) {
        v->Raise_Error(_SC("flatten: maximum recursion depth exceeded"));
        return false;
    }
    SQInteger size = src->Size();
    SQObjectPtr temp;
    for(SQInteger i = 0; i < size; ++i) {
        src->Get(i, temp);
        if(sq_type(temp) == OT_ARRAY && (depth < 0 || depth > 0)) {
            SQInteger next_depth = depth < 0 ? -1 : depth - 1;
            if(!array_flatten_rec(v, _array(temp), dst, next_depth, level + 1)) return false;
        } else {
            dst->Append(temp);
        }
    }
    return true;
}

static SQInteger array_flatten(HSQUIRRELVM v)
{
    SQArray *a = _array(stack_get(v, 1));
    SQInteger depth = 1;
    if(sq_gettop(v) > 1) {
        sq_getinteger(v, 2, &depth);
    }
    SQObjectPtr ret = SQArray::Create(_ss(v), 0);
    if(!array_flatten_rec(v, a, _array(ret), depth, 0)) {
        return SQ_ERROR;
    }
    v->Push(ret);
    return 1;
}

const SQRegFunction SQSharedState::_array_default_delegate_funcz[]={
    {_SC("len"),default_delegate_len,1, _SC("a")},
    {_SC("append"),array_append,2, _SC("a")},
    {_SC("extend"),array_extend,2, _SC("aa")},
    {_SC("push"),array_append,2, _SC("a")},
    {_SC("pop"),array_pop,1, _SC("a")},
    {_SC("top"),array_top,1, _SC("a")},
    {_SC("insert"),array_insert,3, _SC("an")},
    {_SC("remove"),array_remove,2, _SC("an")},
    {_SC("resize"),array_resize,-2, _SC("an")},
    {_SC("reverse"),array_reverse,1, _SC("a")},
    {_SC("sort"),array_sort,-1, _SC("ac")},
    {_SC("slice"),array_slice,-1, _SC("ann")},
    {_SC("weakref"),obj_delegate_weakref,1, NULL },
    {_SC("tostring"),default_delegate_tostring,1, _SC(".")},
    {_SC("clear"),obj_clear,1, _SC(".")},
    {_SC("map"),array_map,2, _SC("ac")},
    {_SC("apply"),array_apply,2, _SC("ac")},
    {_SC("reduce"),array_reduce,-2, _SC("ac.")},
    {_SC("filter"),array_filter,2, _SC("ac")},
    {_SC("find"),array_find,2, _SC("a.")},
    {_SC("contains"),array_contains,2, _SC("a.")},
    {_SC("join"),array_join,-1, _SC("as")},
    {_SC("any"),array_any,-1, _SC("ac")},
    {_SC("all"),array_all,-1, _SC("ac")},
    {_SC("sum"),array_sum,-1, _SC("an")},
    {_SC("unique"),array_unique,1, _SC("a")},
    {_SC("flatten"),array_flatten,-1, _SC("an")},
    {NULL,(SQFUNCTION)0,0,NULL}
};

//STRING DEFAULT DELEGATE//////////////////////////
static SQInteger string_slice(HSQUIRRELVM v)
{
    SQInteger sidx,eidx;
    SQObjectPtr o;
    if(SQ_FAILED(get_slice_params(v,sidx,eidx,o,OT_STRING)))return -1;
    SQInteger slen = _string(o)->_len;
    if(sidx < 0)sidx = slen + sidx;
    if(eidx < 0)eidx = slen + eidx;
    if(eidx < sidx) return sq_throwerror(v,_SC("wrong indexes"));
    if(eidx > slen || sidx < 0) return sq_throwerror(v, _SC("slice out of range"));
    v->Push(_string(o)->Slice(sidx, eidx-sidx));
    return 1;
}

static SQInteger string_find(HSQUIRRELVM v)
{
    SQInteger top,start_idx=0;
    const SQChar *str,*substr,*ret;
    SQInteger slen = 0, sublen = 0;
    if(((top=sq_gettop(v))>1) && SQ_SUCCEEDED(sq_getstringandsize(v,1,&str,&slen)) && SQ_SUCCEEDED(sq_getstringandsize(v,2,&substr,&sublen))){
        if(top>2)sq_getinteger(v,3,&start_idx);
        if((slen>start_idx) && (start_idx>=0)){
            if(sublen == 1 && substr[0] != _SC('\0')) {
                ret = scstrchr(&str[start_idx], substr[0]);
            } else {
                ret = scstrstr(&str[start_idx], substr);
            }
            if(ret){
                sq_pushinteger(v,(SQInteger)(ret-str));
                return 1;
            }
        }
        return 0;
    }
    return sq_throwerror(v,_SC("invalid param"));
}

// Convert ASCII letters only. Unchanged strings, including already-normalized
// keys, can keep their original storage. The caller has checked the range.
SQString *SQString::ChangeCase(SQInteger start, SQInteger end, bool upper)
{
    const SQChar first = upper ? _SC('a') : _SC('A');
    const SQChar last = upper ? _SC('z') : _SC('Z');
    while(start < end && (_val[start] < first || _val[start] > last)) ++start;
    if(start == end) return this;

    auto result = CreateUninterned(_sharedstate, _len);
    if(start) memcpy(result->_val, _val, sq_rsl(start));
    for(SQInteger i = start; i < end; ++i) {
        const SQChar ch = _val[i];
        result->_val[i] = ch >= first && ch <= last ? SQChar(ch ^ 32) : ch;
    }
    if(end < _len) memcpy(result->_val + end, _val + end, sq_rsl(_len - end));
    return result;
}

static SQInteger string_change_case(HSQUIRRELVM v, bool upper)
{
    SQInteger start, end;
    SQObjectPtr input;
    if(SQ_FAILED(get_slice_params(v, start, end, input, OT_STRING))) return -1;
    auto str = _string(input);
    if(start < 0) start += str->_len;
    if(end < 0) end += str->_len;
    if(end < start) return sq_throwerror(v, _SC("wrong indexes"));
    if(end > str->_len || start < 0) return sq_throwerror(v, _SC("slice out of range"));
    v->Push(str->ChangeCase(start, end, upper));
    return 1;
}

static SQInteger string_tolower(HSQUIRRELVM v) { return string_change_case(v, false); }
static SQInteger string_toupper(HSQUIRRELVM v) { return string_change_case(v, true); }

bool sq_nativeclosure_is_string_slice(SQNativeClosure *nclosure) { return nclosure && nclosure->_builtin == SQBuiltin::Slice; }
bool sq_nativeclosure_is_string_find(SQNativeClosure *nclosure) { return nclosure && nclosure->_builtin == SQBuiltin::Find; }
bool sq_nativeclosure_is_string_tolower(SQNativeClosure *nclosure) { return nclosure && nclosure->_builtin == SQBuiltin::Lower; }
bool sq_nativeclosure_is_string_toupper(SQNativeClosure *nclosure) { return nclosure && nclosure->_builtin == SQBuiltin::Upper; }

static bool sq_str_strip_match(SQChar ch, const SQChar *chars, SQInteger chars_len)
{
    if(!chars) return scisspace(ch) != 0;
    for(SQInteger i = 0; i < chars_len; ++i) {
        if(chars[i] == ch) return true;
    }
    return false;
}

static SQInteger string_contains(HSQUIRRELVM v)
{
    const SQChar *str, *needle;
    SQInteger slen = 0, nlen = 0;
    sq_getstringandsize(v, 1, &str, &slen);
    sq_getstringandsize(v, 2, &needle, &nlen);
    sq_pushbool(v, sq_find_substr(str, slen, needle, nlen) != NULL ? SQTrue : SQFalse);
    return 1;
}

static SQInteger string_starts_with(HSQUIRRELVM v)
{
    const SQChar *str, *prefix;
    SQInteger slen = 0, plen = 0;
    sq_getstringandsize(v, 1, &str, &slen);
    sq_getstringandsize(v, 2, &prefix, &plen);
    SQBool ok = (plen <= slen && (plen == 0 || memcmp(str, prefix, (size_t)plen * sizeof(SQChar)) == 0)) ? SQTrue : SQFalse;
    sq_pushbool(v, ok);
    return 1;
}

static SQInteger string_ends_with(HSQUIRRELVM v)
{
    const SQChar *str, *suffix;
    SQInteger slen = 0, suflen = 0;
    sq_getstringandsize(v, 1, &str, &slen);
    sq_getstringandsize(v, 2, &suffix, &suflen);
    SQBool ok = (suflen <= slen && (suflen == 0 || memcmp(str + (slen - suflen), suffix, (size_t)suflen * sizeof(SQChar)) == 0)) ? SQTrue : SQFalse;
    sq_pushbool(v, ok);
    return 1;
}

static SQInteger string_rfind(HSQUIRRELVM v)
{
    const SQChar *str, *needle;
    SQInteger slen = 0, nlen = 0;
    sq_getstringandsize(v, 1, &str, &slen);
    sq_getstringandsize(v, 2, &needle, &nlen);
    SQInteger max_start = slen - nlen;
    if(sq_gettop(v) > 2) {
        SQInteger from_idx = 0;
        sq_getinteger(v, 3, &from_idx);
        if(from_idx < 0) return 0;
        if(from_idx < max_start) max_start = from_idx;
    }
    if(max_start < 0) return 0;
    if(nlen == 0) {
        sq_pushinteger(v, max_start);
        return 1;
    }
    for(SQInteger i = max_start; i >= 0; --i) {
        if(str[i] == needle[0] && memcmp(str + i, needle, (size_t)nlen * sizeof(SQChar)) == 0) {
            sq_pushinteger(v, i);
            return 1;
        }
    }
    return 0;
}

SQString *SQString::Strip(const SQString *set, bool do_left, bool do_right)
{
    const SQChar *str = _val, *chars = set ? set->_val : nullptr;
    const SQInteger slen = _len, chars_len = set ? set->_len : 0;
    SQInteger start = 0;
    SQInteger end = slen;
#ifndef SQUNICODE
    // Long custom sets otherwise cost a linear search for every byte.
    // Index by unsigned byte, including NUL and non-ASCII data.
    if(chars_len > 8 && slen >= 4) {
        bool allowed[256] = {};
        for(SQInteger i = 0; i < chars_len; ++i)
            allowed[(unsigned char)chars[i]] = true;
        if(do_left)
            while(start < end && allowed[(unsigned char)str[start]]) ++start;
        if(do_right)
            while(end > start && allowed[(unsigned char)str[end - 1]]) --end;
    } else
#endif
    {
        if(do_left)
            while(start < end && sq_str_strip_match(str[start], chars, chars_len)) ++start;
        if(do_right)
            while(end > start && sq_str_strip_match(str[end - 1], chars, chars_len)) --end;
    }
    if(start == end) return _string(_sharedstate->GetEmptyString());
    if(start == 0 && end == slen && _instringtable) return this;
    return Create(_sharedstate, str + start, end - start);
}

static SQInteger string_strip_impl(HSQUIRRELVM v, bool do_left, bool do_right)
{
    // A bound environment can replace the receiver after argument checks.
    // Preserve the ordinary fallback for failed string lookups.
    auto string_arg = [v](SQInteger i) -> SQString * {
        const SQChar *text;
        return SQ_SUCCEEDED(sq_getstring(v, i, &text)) ? _string(stack_get(v, i)) : nullptr;
    };
    auto input = string_arg(1);
    auto set = sq_gettop(v) > 1 ? string_arg(2) : nullptr;
    if(input) v->Push(input->Strip(set, do_left, do_right));
    else v->Push(_ss(v)->GetEmptyString());
    return 1;
}

static SQInteger string_strip(HSQUIRRELVM v) { return string_strip_impl(v, true, true); }
static SQInteger string_lstrip(HSQUIRRELVM v) { return string_strip_impl(v, true, false); }
static SQInteger string_rstrip(HSQUIRRELVM v) { return string_strip_impl(v, false, true); }

static SQInteger string_replace(HSQUIRRELVM v)
{
    const SQChar *str, *search, *repl;
    SQInteger slen = 0, search_len = 0, repl_len = 0;
    sq_getstringandsize(v, 1, &str, &slen);
    sq_getstringandsize(v, 2, &search, &search_len);
    sq_getstringandsize(v, 3, &repl, &repl_len);
    SQInteger limit = 0; // <= 0 replaces all (GLib g_string_replace semantics)
    if(sq_gettop(v) > 3) {
        sq_getinteger(v, 4, &limit);
    }
    try {
        std::basic_string<SQChar> out;
        SQInteger replaced = 0;
        if(search_len == 0) {
            SQInteger reps = (limit > 0 && limit < slen + 1) ? limit : (slen + 1);
            if(repl_len > 0 && (size_t)reps > (size_t)INT_MAX / (size_t)repl_len) {
                return sq_throwerror(v, _SC("replace: resulting string too large"));
            }
            size_t total = (size_t)slen + (size_t)reps * (size_t)repl_len;
            if(total > (size_t)INT_MAX) {
                return sq_throwerror(v, _SC("replace: resulting string too large"));
            }
            out.reserve(total);
            for(SQInteger i = 0; i <= slen; ++i) {
                if(limit <= 0 || replaced < limit) {
                    out.append(repl, (size_t)repl_len);
                    replaced++;
                }
                if(i < slen) out.push_back(str[i]);
            }
        } else {
            out.reserve((size_t)slen);
            SQInteger pos = 0;
            while(pos <= slen) {
                if(limit > 0 && replaced >= limit) break;
                const SQChar *found = sq_find_substr(str + pos, slen - pos, search, search_len);
                if(!found) break;
                SQInteger idx = (SQInteger)(found - str);
                if(out.size() + (size_t)(idx - pos) + (size_t)repl_len > (size_t)INT_MAX) {
                    return sq_throwerror(v, _SC("replace: resulting string too large"));
                }
                out.append(str + pos, (size_t)(idx - pos));
                out.append(repl, (size_t)repl_len);
                pos = idx + search_len;
                replaced++;
            }
            if(pos < slen) out.append(str + pos, (size_t)(slen - pos));
        }
        v->Push(SQString::Create(_ss(v), out.data(), (SQInteger)out.size()));
        return 1;
    } catch(const std::exception &) {
        return sq_throwerror(v, _SC("replace: out of memory"));
    }
}

static SQInteger string_split(HSQUIRRELVM v)
{
    const SQChar *str, *sep;
    SQInteger slen, sep_len;
    if(SQ_FAILED(sq_getstringandsize(v, 1, &str, &slen)) ||
       SQ_FAILED(sq_getstringandsize(v, 2, &sep, &sep_len))) return SQ_ERROR;
    SQInteger max_tokens = 0; // Nonpositive limits mean unlimited.
    if(sq_gettop(v) > 2 && SQ_FAILED(sq_getinteger(v, 3, &max_tokens))) return SQ_ERROR;
    auto *source = _string(stack_get(v, 1));
    SQObjectPtr ret = SQArray::Create(_ss(v), 0);
    SQArray *arr = _array(ret);
    // Skip interning short-lived fields, but cap private copies at 2 KiB
    // of text and object headers per split. Beyond that, repeated fields
    // share storage in the string table as before.
    SQInteger budget = 2048 / sizeof(SQChar);
    auto append = [&](SQInteger start, SQInteger length) {
        constexpr SQInteger overhead = sizeof(SQString) / sizeof(SQChar);
        // After the first match, give a bounded multi-field split space
        // for a small batch. A large limit must never size the allocation.
        if(max_tokens > 4 && !arr->Size() && length < slen)
            arr->Reserve(max_tokens < 8 ? max_tokens : 8);
        if(length == slen && (sep_len || max_tokens == 1)) {
            arr->Append(stack_get(v, 1));
        } else if(length > 1 && length <= budget - overhead) {
            budget -= overhead + length;
            arr->Append(SQObjectPtr(source->Slice(start, length)));
        } else {
            arr->Append(SQObjectPtr(SQString::Create(_ss(v), str + start, length)));
        }
    };
    sq_split_fields(str, slen, sep, sep_len, max_tokens, append);
    v->Push(ret);
    return 1;
}

bool sq_nativeclosure_is_string_split(SQNativeClosure *fn)
{
    return fn && !fn->_leaf && !fn->_noutervalues && fn->_function == string_split;
}

static SQInteger string_split_lines(HSQUIRRELVM v)
{
    const SQChar *str;
    SQInteger slen = 0;
    sq_getstringandsize(v, 1, &str, &slen);
    SQBool keep_ends = SQFalse;
    if(sq_gettop(v) > 1) {
        sq_getbool(v, 2, &keep_ends);
    }
    SQObjectPtr ret = SQArray::Create(_ss(v), 0);
    SQArray *arr = _array(ret);
    SQInteger i = 0;
    while(i < slen) {
        SQInteger start = i;
        while(i < slen && str[i] != _SC('\n') && str[i] != _SC('\r')) i++;
        SQInteger eol = i;
        if(i < slen) {
            if(str[i] == _SC('\r') && i + 1 < slen && str[i + 1] == _SC('\n')) i += 2;
            else i += 1;
        }
        SQInteger end = keep_ends ? i : eol;
        arr->Append(SQObjectPtr(SQString::Create(_ss(v), str + start, end - start)));
    }
    v->Push(ret);
    return 1;
}

static SQInteger string_repeat(HSQUIRRELVM v)
{
    const SQChar *str;
    SQInteger slen = 0, count = 0;
    sq_getstringandsize(v, 1, &str, &slen);
    sq_getinteger(v, 2, &count);
    if(count < 0) return sq_throwerror(v, _SC("repeat: count must be non-negative"));
    if(count == 0 || slen == 0) {
        v->Push(SQString::Create(_ss(v), _SC(""), 0));
        return 1;
    }
    if((size_t)count > (size_t)INT_MAX / (size_t)slen) {
        return sq_throwerror(v, _SC("repeat: resulting string too large"));
    }
    try {
        std::basic_string<SQChar> out;
        out.reserve((size_t)slen * (size_t)count);
        for(SQInteger i = 0; i < count; ++i) {
            out.append(str, (size_t)slen);
        }
        v->Push(SQString::Create(_ss(v), out.data(), (SQInteger)out.size()));
        return 1;
    } catch(const std::exception &) {
        return sq_throwerror(v, _SC("repeat: out of memory"));
    }
}

static SQInteger string_pad_impl(HSQUIRRELVM v, bool pad_left)
{
    const SQChar *str;
    SQInteger slen = 0, target_len = 0;
    sq_getstringandsize(v, 1, &str, &slen);
    sq_getinteger(v, 2, &target_len);
    const SQChar *pad = _SC(" ");
    SQInteger pad_len = 1;
    if(sq_gettop(v) > 2) {
        sq_getstringandsize(v, 3, &pad, &pad_len);
    }
    if(target_len <= slen || pad_len == 0) {
        sq_push(v, 1);
        return 1;
    }
    if(target_len > INT_MAX) {
        return sq_throwerror(v, _SC("pad: target length too large"));
    }
    try {
        SQInteger needed = target_len - slen;
        std::basic_string<SQChar> out;
        out.reserve((size_t)target_len);
        if(!pad_left) out.append(str, (size_t)slen);
        SQInteger full = needed / pad_len;
        SQInteger rem = needed % pad_len;
        for(SQInteger i = 0; i < full; ++i) out.append(pad, (size_t)pad_len);
        if(rem > 0) out.append(pad, (size_t)rem);
        if(pad_left) out.append(str, (size_t)slen);
        v->Push(SQString::Create(_ss(v), out.data(), (SQInteger)out.size()));
        return 1;
    } catch(const std::exception &) {
        return sq_throwerror(v, _SC("pad: out of memory"));
    }
}

static SQInteger string_pad_start(HSQUIRRELVM v) { return string_pad_impl(v, true); }
static SQInteger string_pad_end(HSQUIRRELVM v) { return string_pad_impl(v, false); }

SQBuiltin sq_classify_delegate(const SQNativeClosure &method)
{
    const SQFUNCTION function = method._function;
    // These three methods share a function, but each accepts only its own
    // receiver type. An alias must retain the original method's contract.
    if(function == default_delegate_len && method._nparamscheck == 1 && method._typecheck.size() == 1) {
        switch(method._typecheck[0]) {
        case _RT_ARRAY: return SQBuiltin::ArrayLength;
        case _RT_STRING: return SQBuiltin::StringLength;
        case _RT_TABLE: return SQBuiltin::TableLength;
        }
    }
    if(function == array_append) return SQBuiltin::Append;
    if(function == string_strip) return SQBuiltin::Strip;
    if(function == string_lstrip) return SQBuiltin::LeftStrip;
    if(function == string_rstrip) return SQBuiltin::RightStrip;
    if(function == string_find) return SQBuiltin::Find;
    if(function == string_slice) return SQBuiltin::Slice;
    if(function == string_tolower) return SQBuiltin::Lower;
    if(function == string_toupper) return SQBuiltin::Upper;
    if(function == default_delegate_tostring) return SQBuiltin::ToString;
    return SQBuiltin::Generic;
}

const SQRegFunction SQSharedState::_string_default_delegate_funcz[]={
    {_SC("len"),default_delegate_len,1, _SC("s")},
    {_SC("tointeger"),default_delegate_tointeger,-1, _SC("sn")},
    {_SC("tofloat"),default_delegate_tofloat,1, _SC("s")},
    {_SC("tostring"),default_delegate_tostring,1, _SC(".")},
    {_SC("slice"),string_slice,-1, _SC("s n  n")},
    {_SC("find"),string_find,-2, _SC("s s n")},
    {_SC("rfind"),string_rfind,-2, _SC("s s n")},
    {_SC("contains"),string_contains,2, _SC("ss")},
    {_SC("starts_with"),string_starts_with,2, _SC("ss")},
    {_SC("ends_with"),string_ends_with,2, _SC("ss")},
    {_SC("strip"),string_strip,-1, _SC("ss")},
    {_SC("lstrip"),string_lstrip,-1, _SC("ss")},
    {_SC("rstrip"),string_rstrip,-1, _SC("ss")},
    {_SC("replace"),string_replace,-3, _SC("sssn")},
    {_SC("split"),string_split,-2, _SC("ssn")},
    {_SC("split_lines"),string_split_lines,-1, _SC("sb")},
    {_SC("repeat"),string_repeat,2, _SC("sn")},
    {_SC("pad_start"),string_pad_start,-2, _SC("sns")},
    {_SC("pad_end"),string_pad_end,-2, _SC("sns")},
    {_SC("tolower"),string_tolower,-1, _SC("s n n")},
    {_SC("toupper"),string_toupper,-1, _SC("s n n")},
    {_SC("weakref"),obj_delegate_weakref,1, NULL },
    {NULL,(SQFUNCTION)0,0,NULL}
};

//INTEGER DEFAULT DELEGATE//////////////////////////
const SQRegFunction SQSharedState::_number_default_delegate_funcz[]={
    {_SC("tointeger"),default_delegate_tointeger,1, _SC("n|b")},
    {_SC("tofloat"),default_delegate_tofloat,1, _SC("n|b")},
    {_SC("tostring"),default_delegate_tostring,1, _SC(".")},
    {_SC("tochar"),number_delegate_tochar,1, _SC("n|b")},
    {_SC("weakref"),obj_delegate_weakref,1, NULL },
    {NULL,(SQFUNCTION)0,0,NULL}
};

//CLOSURE DEFAULT DELEGATE//////////////////////////
static SQInteger closure_pcall(HSQUIRRELVM v)
{
    return SQ_SUCCEEDED(sq_call(v,sq_gettop(v)-1,SQTrue,SQFalse))?1:SQ_ERROR;
}

static SQInteger closure_call(HSQUIRRELVM v)
{
    SQObjectPtr self = stack_get(v, 1);
    if (sq_type(self) == OT_CLOSURE && (_closure(self)->_function->_bgenerator == false))
    {
        return sq_tailcall(v, sq_gettop(v) - 1);
    }
    if(SQ_FAILED(sq_call(v, sq_gettop(v) - 1, SQTrue, SQTrue))) {
        return SQ_ERROR;
    }

    return 1;
}

static SQInteger _closure_acall(HSQUIRRELVM v,SQBool raiseerror)
{
    SQObjectPtr self = stack_get(v,1);
    SQObjectPtr arr_obj = stack_get(v,2);
    SQArray *aparams=_array(arr_obj);
    SQInteger nparams=aparams->Size();
    if(SQ_FAILED(sq_reservestack(v, nparams + 2))) return SQ_ERROR;
    v->Push(self);
    for(SQInteger i=0;i<nparams;i++)v->Push(aparams->_values[i]);
    return SQ_SUCCEEDED(sq_call(v,nparams,SQTrue,raiseerror))?1:SQ_ERROR;
}

static SQInteger closure_acall(HSQUIRRELVM v)
{
    return _closure_acall(v,SQTrue);
}

static SQInteger closure_pacall(HSQUIRRELVM v)
{
    return _closure_acall(v,SQFalse);
}

static SQInteger closure_bindenv(HSQUIRRELVM v)
{
    if(SQ_FAILED(sq_bindenv(v,1)))
        return SQ_ERROR;
    return 1;
}

static SQInteger closure_getroot(HSQUIRRELVM v)
{
    if(SQ_FAILED(sq_getclosureroot(v,-1)))
        return SQ_ERROR;
    return 1;
}

static SQInteger closure_setroot(HSQUIRRELVM v)
{
    if(SQ_FAILED(sq_setclosureroot(v,-2)))
        return SQ_ERROR;
    return 1;
}

static SQInteger closure_getinfos(HSQUIRRELVM v) {
    SQObject o = stack_get(v,1);
    SQTable *res = SQTable::Create(_ss(v),4);
    if(sq_type(o) == OT_CLOSURE) {
        SQFunctionProto *f = _closure(o)->_function;
        SQInteger nparams = f->_nparameters + (f->_varparams?1:0);
        SQObjectPtr params = SQArray::Create(_ss(v),nparams);
    SQObjectPtr defparams = SQArray::Create(_ss(v),f->_ndefaultparams);
        for(SQInteger n = 0; n<f->_nparameters; n++) {
            _array(params)->Set((SQInteger)n,f->_parameters[n]);
        }
    for(SQInteger j = 0; j<f->_ndefaultparams; j++) {
            _array(defparams)->Set((SQInteger)j,_closure(o)->_defaultparams[j]);
        }
        if(f->_varparams) {
            _array(params)->Set(nparams-1,SQString::Create(_ss(v),_SC("..."),-1));
        }
        res->NewSlot(SQString::Create(_ss(v),_SC("native"),-1),false);
        res->NewSlot(SQString::Create(_ss(v),_SC("name"),-1),f->_name);
        res->NewSlot(SQString::Create(_ss(v),_SC("src"),-1),f->_sourcename);
        res->NewSlot(SQString::Create(_ss(v),_SC("parameters"),-1),params);
        res->NewSlot(SQString::Create(_ss(v),_SC("varargs"),-1),f->_varparams);
    res->NewSlot(SQString::Create(_ss(v),_SC("defparams"),-1),defparams);
    }
    else { //OT_NATIVECLOSURE
        SQNativeClosure *nc = _nativeclosure(o);
        res->NewSlot(SQString::Create(_ss(v),_SC("native"),-1),true);
        res->NewSlot(SQString::Create(_ss(v),_SC("name"),-1),nc->_name);
        res->NewSlot(SQString::Create(_ss(v),_SC("paramscheck"),-1),nc->_nparamscheck);
        SQObjectPtr typecheck;
        if(nc->_typecheck.size() > 0) {
            typecheck =
                SQArray::Create(_ss(v), nc->_typecheck.size());
            for(SQUnsignedInteger n = 0; n<nc->_typecheck.size(); n++) {
                    _array(typecheck)->Set((SQInteger)n,nc->_typecheck[n]);
            }
        }
        res->NewSlot(SQString::Create(_ss(v),_SC("typecheck"),-1),typecheck);
    }
    v->Push(res);
    return 1;
}

static SQInteger closure_begin(HSQUIRRELVM v)
{
    SQObjectPtr self = stack_get(v, 1);
    if(sq_type(self) != OT_CLOSURE) {
        return sq_throwerror(v, _SC("begin can be called only on closures"));
    }

    if(!_closure(self)->_function->_bgenerator) {
        return sq_throwerror(v, _SC("begin requires a generator-style function (contains 'yield')"));
    }

    SQInteger top = sq_gettop(v);
    SQInteger arg_last = top;

    AsyncPendingInvocation pending;
    pending.has_callback = SQFalse;

    if(top >= 2) {
        SQObjectType t = sq_gettype(v, top);
        if(t == OT_CLOSURE || t == OT_NATIVECLOSURE) {
            pending.callback = stack_get(v, top);
            pending.has_callback = SQTrue;
            arg_last = top - 1;
        }
    }

    SQInteger nparams = 1 + ((arg_last >= 2) ? (arg_last - 1) : 0);
    if(SQ_FAILED(sq_reservestack(v, nparams + 2))) return SQ_ERROR;
    v->Push(self);
    v->Push(v->_roottable);
    for(SQInteger i = 2; i <= arg_last; i++) {
        v->Push(stack_get(v, i));
    }

    if(SQ_FAILED(sq_call(v, nparams, SQTrue, SQTrue))) {
        sq_settop(v, top);
        return SQ_ERROR;
    }

    if(sq_gettype(v, -1) != OT_GENERATOR) {
        sq_settop(v, top);
        return sq_throwerror(v, _SC("begin expected a generator result"));
    }

    pending.generator = stack_get(v, -1);
    sq_settop(v, top);

    SQInteger resume_top = sq_gettop(v);
    v->Push(pending.generator);
    if(SQ_FAILED(sq_resume(v, SQTrue, SQTrue))) {
        sq_settop(v, resume_top);
        return SQ_ERROR;
    }
    sq_settop(v, resume_top);

    SQGenerator *gen = _generator(pending.generator);
    if(gen->_state == SQGenerator::eDead) {
        if(pending.has_callback) {
            SQInteger cb_top = sq_gettop(v);
            v->Push(pending.callback);
            sq_pushnull(v);
            if(SQ_FAILED(sq_call(v, 1, SQFalse, SQTrue))) {
                sq_settop(v, cb_top);
                return SQ_ERROR;
            }
            sq_settop(v, cb_top);
        }
    }
    else {
        AsyncPendingMap *map = async_pending_get(_ss(v), true);
        SQWeakRef *wr = _closure(self)->GetWeakRef(OT_CLOSURE);
        AsyncPendingEntry &entry = (*map)[wr];
        entry.closure_weakref = wr;
        entry.queue.push_back(pending);
    }

    v->Push(pending.generator);
    return 1;
}

static SQInteger closure_end(HSQUIRRELVM v)
{
    SQObjectPtr self = stack_get(v, 1);
    if(sq_type(self) != OT_CLOSURE) {
        return sq_throwerror(v, _SC("end can be called only on closures"));
    }

    AsyncPendingMap *map = async_pending_get(_ss(v), false);
    SQWeakRef *wr = _closure(self)->_weakref;
    if(!map || !wr) {
        return sq_throwerror(v, _SC("end called with no pending begin invocation"));
    }

    AsyncPendingMap::iterator it = map->find(wr);
    if(it == map->end() || it->second.queue.empty()) {
        return sq_throwerror(v, _SC("end called with no pending begin invocation"));
    }

    AsyncPendingInvocation pending = it->second.queue.front();
    SQObjectPtr wr_owner = it->second.closure_weakref;
    it->second.queue.pop_front();
    if(it->second.queue.empty()) map->erase(it);

    SQInteger resume_top = sq_gettop(v);
    v->Push(pending.generator);
    if(SQ_FAILED(sq_resume(v, SQTrue, SQTrue))) {
        sq_settop(v, resume_top);
        return SQ_ERROR;
    }
    sq_settop(v, resume_top);

    SQGenerator *gen = _generator(pending.generator);
    if(gen->_state == SQGenerator::eDead) {
        if(pending.has_callback) {
            SQInteger cb_top = sq_gettop(v);
            v->Push(pending.callback);
            sq_pushnull(v);
            if(SQ_FAILED(sq_call(v, 1, SQFalse, SQTrue))) {
                sq_settop(v, cb_top);
                return SQ_ERROR;
            }
            sq_settop(v, cb_top);
        }

        sq_pushbool(v, SQTrue);
        return 1;
    }

    AsyncPendingEntry &entry = (*map)[wr];
    entry.closure_weakref = wr;
    entry.queue.push_front(pending);
    sq_pushbool(v, SQFalse);
    return 1;
}



const SQRegFunction SQSharedState::_closure_default_delegate_funcz[]={
    {_SC("call"),closure_call,-1, _SC("c")},
    {_SC("begin"),closure_begin,-1, _SC("c")},
    {_SC("end"),closure_end,1, _SC("c")},
    {_SC("pcall"),closure_pcall,-1, _SC("c")},
    {_SC("acall"),closure_acall,2, _SC("ca")},
    {_SC("pacall"),closure_pacall,2, _SC("ca")},
    {_SC("weakref"),obj_delegate_weakref,1, NULL },
    {_SC("tostring"),default_delegate_tostring,1, _SC(".")},
    {_SC("bindenv"),closure_bindenv,2, _SC("c x|y|t")},
    {_SC("getinfos"),closure_getinfos,1, _SC("c")},
    {_SC("getroot"),closure_getroot,1, _SC("c")},
    {_SC("setroot"),closure_setroot,2, _SC("ct")},
    {NULL,(SQFUNCTION)0,0,NULL}
};

//GENERATOR DEFAULT DELEGATE
static SQInteger generator_getstatus(HSQUIRRELVM v)
{
    SQObject &o=stack_get(v,1);
    switch(_generator(o)->_state){
        case SQGenerator::eSuspended:v->Push(SQString::Create(_ss(v),_SC("suspended")));break;
        case SQGenerator::eRunning:v->Push(SQString::Create(_ss(v),_SC("running")));break;
        case SQGenerator::eDead:v->Push(SQString::Create(_ss(v),_SC("dead")));break;
    }
    return 1;
}

const SQRegFunction SQSharedState::_generator_default_delegate_funcz[]={
    {_SC("getstatus"),generator_getstatus,1, _SC("g")},
    {_SC("weakref"),obj_delegate_weakref,1, NULL },
    {_SC("tostring"),default_delegate_tostring,1, _SC(".")},
    {NULL,(SQFUNCTION)0,0,NULL}
};

//THREAD DEFAULT DELEGATE
static SQInteger thread_call(HSQUIRRELVM v)
{
    SQObjectPtr o = stack_get(v,1);
    if(sq_type(o) == OT_THREAD) {
        SQInteger nparams = sq_gettop(v);
        if(SQ_FAILED(sq_reservestack(_thread(o), nparams + 2))) {
            return sq_throwerror(v, _SC("stack overflow"));
        }
        _thread(o)->Push(_thread(o)->_roottable);
        for(SQInteger i = 2; i<(nparams+1); i++)
            sq_move(_thread(o),v,i);
        if(SQ_SUCCEEDED(sq_call(_thread(o),nparams,SQTrue,SQTrue))) {
            sq_move(v,_thread(o),-1);
            sq_pop(_thread(o),1);
            return 1;
        }
        v->_lasterror = _thread(o)->_lasterror;
        return SQ_ERROR;
    }
    return sq_throwerror(v,_SC("wrong parameter"));
}

static SQInteger thread_wakeup(HSQUIRRELVM v)
{
    SQObjectPtr o = stack_get(v,1);
    if(sq_type(o) == OT_THREAD) {
        SQVM *thread = _thread(o);
        SQInteger state = sq_getvmstate(thread);
        if(state != SQ_VMSTATE_SUSPENDED) {
            switch(state) {
                case SQ_VMSTATE_IDLE:
                    return sq_throwerror(v,_SC("cannot wakeup a idle thread"));
                break;
                case SQ_VMSTATE_RUNNING:
                    return sq_throwerror(v,_SC("cannot wakeup a running thread"));
                break;
            }
        }

        SQInteger wakeupret = sq_gettop(v)>1?SQTrue:SQFalse;
        if(wakeupret) {
            sq_move(thread,v,2);
        }
        if(SQ_SUCCEEDED(sq_wakeupvm(thread,wakeupret,SQTrue,SQTrue,SQFalse))) {
            sq_move(v,thread,-1);
            sq_pop(thread,1); //pop retval
            if(sq_getvmstate(thread) == SQ_VMSTATE_IDLE) {
                sq_settop(thread,1); //pop roottable
            }
            return 1;
        }
        sq_settop(thread,1);
        v->_lasterror = thread->_lasterror;
        return SQ_ERROR;
    }
    return sq_throwerror(v,_SC("wrong parameter"));
}

static SQInteger thread_wakeupthrow(HSQUIRRELVM v)
{
    SQObjectPtr o = stack_get(v,1);
    if(sq_type(o) == OT_THREAD) {
        SQVM *thread = _thread(o);
        SQInteger state = sq_getvmstate(thread);
        if(state != SQ_VMSTATE_SUSPENDED) {
            switch(state) {
                case SQ_VMSTATE_IDLE:
                    return sq_throwerror(v,_SC("cannot wakeup a idle thread"));
                break;
                case SQ_VMSTATE_RUNNING:
                    return sq_throwerror(v,_SC("cannot wakeup a running thread"));
                break;
            }
        }

        sq_move(thread,v,2);
        sq_throwobject(thread);
        SQBool rethrow_error = SQTrue;
        if(sq_gettop(v) > 2) {
            sq_getbool(v,3,&rethrow_error);
        }
        if(SQ_SUCCEEDED(sq_wakeupvm(thread,SQFalse,SQTrue,SQTrue,SQTrue))) {
            sq_move(v,thread,-1);
            sq_pop(thread,1); //pop retval
            if(sq_getvmstate(thread) == SQ_VMSTATE_IDLE) {
                sq_settop(thread,1); //pop roottable
            }
            return 1;
        }
        sq_settop(thread,1);
        if(rethrow_error) {
            v->_lasterror = thread->_lasterror;
            return SQ_ERROR;
        }
        return SQ_OK;
    }
    return sq_throwerror(v,_SC("wrong parameter"));
}

static SQInteger thread_getstatus(HSQUIRRELVM v)
{
    SQObjectPtr &o = stack_get(v,1);
    switch(sq_getvmstate(_thread(o))) {
        case SQ_VMSTATE_IDLE:
            sq_pushstring(v,_SC("idle"),-1);
        break;
        case SQ_VMSTATE_RUNNING:
            sq_pushstring(v,_SC("running"),-1);
        break;
        case SQ_VMSTATE_SUSPENDED:
            sq_pushstring(v,_SC("suspended"),-1);
        break;
        default:
            return sq_throwerror(v,_SC("internal VM error"));
    }
    return 1;
}

static SQInteger thread_getstackinfos(HSQUIRRELVM v)
{
    SQObjectPtr o = stack_get(v,1);
    if(sq_type(o) == OT_THREAD) {
        SQVM *thread = _thread(o);
        SQInteger threadtop = sq_gettop(thread);
        SQInteger level;
        sq_getinteger(v,-1,&level);
        SQRESULT res = __getcallstackinfos(thread,level);
        if(SQ_FAILED(res))
        {
            sq_settop(thread,threadtop);
            if(sq_type(thread->_lasterror) == OT_STRING) {
                sq_throwerror(v,_stringval(thread->_lasterror));
            }
            else {
                sq_throwerror(v,_SC("unknown error"));
            }
        }
        if(res > 0) {
            //some result
            sq_move(v,thread,-1);
            sq_settop(thread,threadtop);
            return 1;
        }
        //no result
        sq_settop(thread,threadtop);
        return 0;

    }
    return sq_throwerror(v,_SC("wrong parameter"));
}

const SQRegFunction SQSharedState::_thread_default_delegate_funcz[] = {
    {_SC("call"), thread_call, -1, _SC("v")},
    {_SC("wakeup"), thread_wakeup, -1, _SC("v")},
    {_SC("wakeupthrow"), thread_wakeupthrow, -2, _SC("v.b")},
    {_SC("getstatus"), thread_getstatus, 1, _SC("v")},
    {_SC("weakref"),obj_delegate_weakref,1, NULL },
    {_SC("getstackinfos"),thread_getstackinfos,2, _SC("vn")},
    {_SC("tostring"),default_delegate_tostring,1, _SC(".")},
    {NULL,(SQFUNCTION)0,0,NULL}
};

static SQInteger class_getattributes(HSQUIRRELVM v)
{
    return SQ_SUCCEEDED(sq_getattributes(v,-2))?1:SQ_ERROR;
}

static SQInteger class_setattributes(HSQUIRRELVM v)
{
    return SQ_SUCCEEDED(sq_setattributes(v,-3))?1:SQ_ERROR;
}

static SQInteger class_instance(HSQUIRRELVM v)
{
    return SQ_SUCCEEDED(sq_createinstance(v,-1))?1:SQ_ERROR;
}

static SQInteger class_getbase(HSQUIRRELVM v)
{
    return SQ_SUCCEEDED(sq_getbase(v,-1))?1:SQ_ERROR;
}

static SQInteger class_newmember(HSQUIRRELVM v)
{
    SQInteger top = sq_gettop(v);
    SQBool bstatic = SQFalse;
    if(top == 5)
    {
        sq_tobool(v,-1,&bstatic);
        sq_pop(v,1);
    }

    if(top < 4) {
        sq_pushnull(v);
    }
    return SQ_SUCCEEDED(sq_newmember(v,-4,bstatic))?1:SQ_ERROR;
}

static SQInteger class_rawnewmember(HSQUIRRELVM v)
{
    SQInteger top = sq_gettop(v);
    SQBool bstatic = SQFalse;
    if(top == 5)
    {
        sq_tobool(v,-1,&bstatic);
        sq_pop(v,1);
    }

    if(top < 4) {
        sq_pushnull(v);
    }
    return SQ_SUCCEEDED(sq_rawnewmember(v,-4,bstatic))?1:SQ_ERROR;
}

const SQRegFunction SQSharedState::_class_default_delegate_funcz[] = {
    {_SC("getattributes"), class_getattributes, 2, _SC("y.")},
    {_SC("setattributes"), class_setattributes, 3, _SC("y..")},
    {_SC("rawget"),container_rawget,2, _SC("y")},
    {_SC("rawset"),container_rawset,3, _SC("y")},
    {_SC("rawin"),container_rawexists,2, _SC("y")},
    {_SC("weakref"),obj_delegate_weakref,1, NULL },
    {_SC("tostring"),default_delegate_tostring,1, _SC(".")},
    {_SC("instance"),class_instance,1, _SC("y")},
    {_SC("getbase"),class_getbase,1, _SC("y")},
    {_SC("newmember"),class_newmember,-3, _SC("y")},
    {_SC("rawnewmember"),class_rawnewmember,-3, _SC("y")},
    {NULL,(SQFUNCTION)0,0,NULL}
};


static SQInteger instance_getclass(HSQUIRRELVM v)
{
    if(SQ_SUCCEEDED(sq_getclass(v,1)))
        return 1;
    return SQ_ERROR;
}

const SQRegFunction SQSharedState::_instance_default_delegate_funcz[] = {
    {_SC("getclass"), instance_getclass, 1, _SC("x")},
    {_SC("rawget"),container_rawget,2, _SC("x")},
    {_SC("rawset"),container_rawset,3, _SC("x")},
    {_SC("rawin"),container_rawexists,2, _SC("x")},
    {_SC("weakref"),obj_delegate_weakref,1, NULL },
    {_SC("tostring"),default_delegate_tostring,1, _SC(".")},
    {NULL,(SQFUNCTION)0,0,NULL}
};

static SQInteger weakref_ref(HSQUIRRELVM v)
{
    if(SQ_FAILED(sq_getweakrefval(v,1)))
        return SQ_ERROR;
    return 1;
}

const SQRegFunction SQSharedState::_weakref_default_delegate_funcz[] = {
    {_SC("ref"),weakref_ref,1, _SC("r")},
    {_SC("weakref"),obj_delegate_weakref,1, NULL },
    {_SC("tostring"),default_delegate_tostring,1, _SC(".")},
    {NULL,(SQFUNCTION)0,0,NULL}
};

bool sq_nativeclosure_is_table_setdelegate(SQNativeClosure *nclosure)
{
    return nclosure && nclosure->_function == table_setdelegate;
}

bool sq_nativeclosure_is_array_filter(SQNativeClosure *nclosure)
{
    return nclosure && nclosure->_function == array_filter;
}

bool sq_nativeclosure_is_array_map(SQNativeClosure *nclosure)
{
    return nclosure && nclosure->_function == array_map;
}

bool sq_nativeclosure_is_array_reduce(SQNativeClosure *nclosure)
{
    return nclosure && nclosure->_function == array_reduce;
}

bool sq_nativeclosure_is_array_sort(SQNativeClosure *nclosure)
{
    return nclosure && nclosure->_function == array_sort;
}

bool sq_nativeclosure_is_array_clear(SQNativeClosure *nclosure)
{
    return nclosure && nclosure->_function == obj_clear && nclosure->_nparamscheck == 1 &&
        nclosure->_typecheck.size() == 1 && nclosure->_typecheck[0] == -1;
}

bool sq_nativeclosure_is_array_pop(SQNativeClosure *nclosure)
{
    return nclosure && nclosure->_function == array_pop;
}
