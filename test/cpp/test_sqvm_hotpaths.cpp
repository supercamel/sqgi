#include "sqpcheader.h"
#include "sqvm.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqtable.h"
#include "sqarray.h"
#include "sqstring.h"
#include "sqmembercache.h"
#ifdef SQ_ENABLE_JIT
#include "jit/sqjit_context.h"
#include "jit/sqjit_observe.h"
#include "jit/sqjit_platform.h"
#endif
#include <stdio.h>

static int releases;
static SQInteger replacement_length(HSQUIRRELVM v)
{
    sq_pushinteger(v, 92);
    return 1;
}

static SQInteger read_captures(HSQUIRRELVM v)
{
    SQInteger first, second;
    if(SQ_FAILED(sq_getinteger(v, 2, &first)) || SQ_FAILED(sq_getinteger(v, 3, &second)))
        return sq_throwerror(v, _SC("missing native captures"));
    sq_pushinteger(v, 100 * first + second);
    return 1;
}

static bool check_native_captures(SQVM *v)
{
    sq_pushinteger(v, 17);
    sq_pushinteger(v, 23);
    sq_newclosure(v, read_captures, 2);
    sq_pushroottable(v);
    if(SQ_FAILED(sq_bindenv(v, -2))) return false;
    sq_pushinteger(v, 31);
    if(SQ_FAILED(sq_setfreevariable(v, -2, 1))) return false;
    SQInteger value;
    if(!sq_getfreevariable(v, -2, 1) || SQ_FAILED(sq_getinteger(v, -1, &value)) || value != 17)
        return false;
    sq_pop(v, 1);
    if(sq_getfreevariable(v, -1, 2)) return false;
    sq_pushroottable(v);
    if(SQ_FAILED(sq_call(v, 1, SQTrue, SQTrue))) return false;
    bool ok = SQ_SUCCEEDED(sq_getinteger(v, -1, &value)) && value == 2331;
    sq_pop(v, 3);
    return ok;
}

static SQRESULT leaf_length(SQUserPointer, const void *, SQInteger, SQUnsignedInteger,
    HSQOBJECT *result, const SQChar **)
{
    result->_type = OT_INTEGER;
    result->_unVal.nInteger = 71;
    return SQ_OK;
}

// Both the literal len shortcut and compiled code must consult the live
// closure. Bind the array method through the embedding API after warmup.
static bool check_bound_array_delegate(SQVM *v)
{
    const SQInteger owner = sq_gettop(v) + 1;
    sq_newarray(v, 6); // Strong owner of the bound environment.
    const SQChar *source = _SC("return function(a) { local n=a.len(); return n+1 }");
    if(SQ_FAILED(sq_compilebuffer(v, source, scstrlen(source), _SC("bound-len"), SQTrue))) return false;
    sq_pushroottable(v);
    if(SQ_FAILED(sq_call(v, 1, SQTrue, SQTrue))) return false;
    auto length = [v](SQInteger expected) {
        sq_pushroottable(v);
        sq_newarray(v, 2);
        if(SQ_FAILED(sq_call(v, 2, SQTrue, SQTrue))) return false;
        SQInteger n = 0;
        bool ok = SQ_SUCCEEDED(sq_getinteger(v, -1, &n)) && n == expected;
        sq_pop(v, 1);
        return ok;
    };
    for(int i = 0; i < 32; ++i) if(!length(3)) return false;
    sq_getdefaultdelegate(v, OT_ARRAY);
    sq_pushstring(v, _SC("len"), -1);
    if(SQ_FAILED(sq_rawget(v, -2))) return false;
    sq_push(v, owner);
    if(SQ_FAILED(sq_bindenv(v, -2))) return false;
    sq_remove(v, -2);
    sq_pushstring(v, _SC("len"), -1);
    sq_push(v, -2);
    if(SQ_FAILED(sq_rawset(v, -4))) return false;
    sq_pop(v, 2);
    return length(7) && length(7);
}

static bool check_changed_params(SQVM *v)
{
    sq_getdefaultdelegate(v, OT_ARRAY);
    sq_pushstring(v, _SC("push"), -1);
    if(SQ_FAILED(sq_rawget(v, -2)) || SQ_FAILED(sq_setparamscheck(v, 2, _SC("ai")))) return false;
    sq_pop(v, 2);
    const SQChar *source = _SC("local a = []; a.push(1); try { a.push(null) } "
        "catch (e) { return a.len() == 1 } return false");
    if(SQ_FAILED(sq_compilebuffer(v, source, scstrlen(source), _SC("checked-push"), SQTrue))) return false;
    sq_pushroottable(v);
    if(SQ_FAILED(sq_call(v, 1, SQTrue, SQTrue))) return false;
    SQBool result = SQFalse;
    bool ok = SQ_SUCCEEDED(sq_getbool(v, -1, &result)) && result;
    sq_pop(v, 2);
    return ok;
}

// A prepared call has to use the current native method, including a
// replacement built-in with a different operation or a custom callback.
static bool check_case_delegate(SQVM *v)
{
    const SQInteger top = sq_gettop(v);
    const SQChar *source = _SC("return function(s) { local result=s.tolower(); return result }");
    if(SQ_FAILED(sq_compilebuffer(v, source, scstrlen(source), _SC("live-case"), SQTrue))) return false;
    sq_pushroottable(v);
    if(SQ_FAILED(sq_call(v, 1, SQTrue, SQTrue))) return false;
    auto converted = [v](const SQChar *expected) {
        sq_pushroottable(v);
        sq_pushstring(v, _SC("Ex"), -1);
        if(SQ_FAILED(sq_call(v, 2, SQTrue, SQTrue))) return false;
        const SQChar *result;
        SQInteger n;
        bool ok = expected ? SQ_SUCCEEDED(sq_getstring(v, -1, &result)) && !scstrcmp(result, expected)
                           : SQ_SUCCEEDED(sq_getinteger(v, -1, &n)) && n == 92;
        sq_pop(v, 1);
        return ok;
    };
    for(int i = 0; i < 32; ++i) if(!converted(_SC("ex"))) return false;
    sq_getdefaultdelegate(v, OT_STRING);
    sq_pushstring(v, _SC("tolower"), -1);
    sq_pushstring(v, _SC("toupper"), -1);
    if(SQ_FAILED(sq_rawget(v, -3)) || SQ_FAILED(sq_rawset(v, -3))) return false;
    sq_pop(v, 1);
    if(!converted(_SC("EX"))) return false;
    sq_getdefaultdelegate(v, OT_STRING);
    sq_pushstring(v, _SC("tolower"), -1);
    sq_newclosure(v, replacement_length, 0);
    if(SQ_FAILED(sq_rawset(v, -3))) return false;
    sq_pop(v, 1);
    bool ok = converted(NULL);
    sq_settop(v, top);
    return ok;
}

static SQInteger replacement_split(HSQUIRRELVM v)
{
    sq_newarray(v, 7);
    return 1;
}

static bool check_split_delegate(SQVM *v)
{
    const SQInteger top = sq_gettop(v);
    const SQChar *source = _SC("local s=\"a:b\"; return function(n) { local total=0; "
        "for(local i=0; i<n; ++i) total+=s.split(\":\", 2).len(); return total }");
    if(SQ_FAILED(sq_compilebuffer(v, source, scstrlen(source), _SC("live-split"), SQTrue))) return false;
    sq_pushroottable(v);
    if(SQ_FAILED(sq_call(v, 1, SQTrue, SQTrue))) return false;
    auto count = [v](SQInteger expected) {
        sq_pushroottable(v);
        sq_pushinteger(v, 8);
        if(SQ_FAILED(sq_call(v, 2, SQTrue, SQTrue))) return false;
        SQInteger n;
        bool ok = SQ_SUCCEEDED(sq_getinteger(v, -1, &n)) && n == expected;
        sq_pop(v, 1);
        return ok;
    };
    for(int i = 0; i < 32; ++i) if(!count(16)) return false;
    sq_getdefaultdelegate(v, OT_STRING);
    sq_pushstring(v, _SC("split"), -1);
    sq_newclosure(v, replacement_split, 0);
    // Keep arity and parameter masks identical to the original method.
    if(SQ_FAILED(sq_setparamscheck(v, -2, _SC("ssn"))) || SQ_FAILED(sq_rawset(v, -3))) return false;
    sq_pop(v, 1);
    bool ok = count(56) && count(56);
    sq_settop(v, top);
    return ok;
}

static bool check_live_string_delegate(SQVM *v)
{
    const SQChar *source = _SC("return function(s) { local n=s.len(); return n+1 }");
    if(SQ_FAILED(sq_compilebuffer(v, source, scstrlen(source), _SC("live-len"), SQTrue))) return false;
    sq_pushroottable(v);
    if(SQ_FAILED(sq_call(v, 1, SQTrue, SQTrue))) return false;
    auto length = [v](SQInteger expected) {
        sq_pushroottable(v);
        sq_pushstring(v, _SC("a\0b"), 3);
        if(SQ_FAILED(sq_call(v, 2, SQTrue, SQTrue))) return false;
        SQInteger n = 0;
        bool ok = SQ_SUCCEEDED(sq_getinteger(v, -1, &n)) && n == expected;
        sq_pop(v, 1);
        return ok;
    };
    for(int i = 0; i < 32; ++i) if(!length(4)) return false;
    // In-place changes do not pass through SQTable's mutation barrier.
    sq_getdefaultdelegate(v, OT_STRING);
    sq_pushstring(v, _SC("len"), -1);
    if(SQ_FAILED(sq_rawget(v, -2)) || SQ_FAILED(sq_setnativeleaf(v, -1, leaf_length, NULL))) return false;
    sq_pop(v, 2);
    if(!length(72) || !length(72)) return false;
    sq_getdefaultdelegate(v, OT_STRING);
    sq_pushstring(v, _SC("len"), -1);
    sq_newclosure(v, replacement_length, 0);
    if(SQ_FAILED(sq_rawset(v, -3))) return false;
    sq_pop(v, 1);
    return length(93) && length(93);
}

static SQInteger count_release(SQUserPointer, SQInteger)
{
    ++releases;
    return 0;
}

// Hand-built functions can have no source records. With records, the
// function's starting line and the current frame's line can differ.
static bool check_debug_lines(SQVM *v, bool mapped)
{
    SQObjectPtr owner(SQFunctionProto::Create(_ss(v), 2, 0, 0, 0, 0, mapped ? 2 : 0, 0, 0));
    auto *p = _funcproto(owner);
    p->_stacksize = 1;
    p->_varparams = 0;
    p->_bgenerator = false;
    p->_instructions[0] = SQInstruction(_OP_LOADINT, 0, 1);
    p->_instructions[1] = SQInstruction(_OP_RETURN, 1, 0);
    if(mapped) {
        p->_lineinfos[0] = {12, 0};
        p->_lineinfos[1] = {19, 1};
    }
    SQObjectPtr closure(SQClosure::Create(_ss(v), p, _table(v->_roottable)->GetWeakRef(OT_TABLE)));
    if(!v->StartCall(_closure(closure), -1, 0, v->_top, false)) return false;
    v->ci->_ip = p->_instructions + 2; // The VM advances the cursor before executing RETURN.
    SQFunctionInfo function = {};
    SQStackInfos frame = {};
    const bool ok = SQ_SUCCEEDED(sq_getfunctioninfo(v, 0, &function)) && function.line == (mapped ? 12 : -1) &&
        SQ_SUCCEEDED(sq_stackinfos(v, 0, &frame)) && frame.line == (mapped ? 19 : -1);
    v->LeaveFrame();
    return ok;
}

// LeaveFrame clears from the top down. When the upper hook grows the
// stack, cleanup must resume at the next slot on the relocated stack.
static bool check_frame_cleanup()
{
    SQVM *v = sq_open(64);
    sq_pushinteger(v, 42);
    const SQInteger start = v->_top;
    struct Trace {
        SQVM *vm;
        SQInteger top;
        int order;
        bool ok;
    } trace = {v, start, 0, true};
    struct Entry { Trace *trace; int id; };
    auto push = [&](int id) {
        auto *e = static_cast<Entry *>(sq_newuserdata(v, sizeof(Entry)));
        e->trace = &trace;
        e->id = id;
        sq_setreleasehook(v, -1, [](SQUserPointer data, SQInteger) -> SQInteger {
            auto *entry = static_cast<Entry *>(data);
            auto &t = *entry->trace;
            t.order = t.order * 10 + entry->id;
            if(t.vm->_top != t.top || t.vm->ci != nullptr) t.ok = false;
            if(entry->id == 2 && SQ_FAILED(sq_reservestack(t.vm, 8192))) t.ok = false;
            return 0;
        });
    };
    if(!v->EnterFrame(start, start, false)) { sq_close(v); return false; }
    push(1);
    sq_pushinteger(v, 7);
    push(2);
    sq_push(v, -1); // A shared owner, then the final release.
    sq_pushbool(v, SQTrue);
    sq_pushnull(v);
    const SQInteger end = v->_top;
    v->LeaveFrame();
    bool ok = trace.ok && trace.order == 21 && v->_top == start &&
        v->_stack.size() >= 8192 && v->Registers() == v->_stack._vals &&
        sq_type(v->Top()) == OT_INTEGER && _integer(v->Top()) == 42;
    for(SQInteger i = start; i <= end; ++i)
        if(sq_type(v->_stack[i]) != OT_NULL || _rawval(v->_stack[i]) != 0) ok = false;
    sq_close(v);
    return ok;
}

struct ReleaseWitness {
    SQVM *vm;
    int calls;
    SQInstruction *next;

    void push() {
        *static_cast<ReleaseWitness **>(sq_newuserdata(vm, sizeof(ReleaseWitness *))) = this;
        sq_setreleasehook(vm, -1, [](SQUserPointer data, SQInteger) -> SQInteger {
            auto *w = *static_cast<ReleaseWitness **>(data);
            ++w->calls;
            w->next = w->vm->ci ? w->vm->ci->_ip : nullptr;
            return 0;
        });
    }
};

// Use exact bytecode so the compiler cannot move the last reference drop.
// The hook must see the instruction after the write, even on a taken jump.
static bool check_final_release(SQVM *v, SQInstruction first, SQInstruction second,
    SQInteger input, const SQObjectPtr &expected)
{
    const SQInteger top = sq_gettop(v);
    SQObjectPtr owner(SQFunctionProto::Create(_ss(v), 4, 2, 5, 0, 0, 0, 0, 0));
    auto *p = _funcproto(owner);
    p->_stacksize = 5;
    p->_varparams = 0;
    p->_bgenerator = false;
    const bool prepare = second.op == _OP_PREPCALLK;
    p->_literals[0] = SQInteger(prepare ? 0 : 5);
    p->_literals[1] = SQInteger(7);
    p->_instructions[0] = first;
    p->_instructions[1] = second;
    p->_instructions[2] = second.op == _OP_FOREACH ?
        SQInstruction(_OP_POSTFOREACH, 0, 1, 1) : SQInstruction(_OP_RETURN, 1, prepare ? 4 : 2);
    p->_instructions[3] = SQInstruction(_OP_RETURN, 1, 3);
    v->Push(SQClosure::Create(_ss(v), p, _table(v->_roottable)->GetWeakRef(OT_TABLE)));
    if(second.op == _OP_FOREACH) sq_newarray(v, 1);
    else sq_newtable(v); // r0[0] = 3
    sq_pushinteger(v, 0);
    sq_pushinteger(v, 3);
    if(SQ_FAILED(sq_rawset(v, -3))) { sq_settop(v, top); return false; }

    if(prepare) {
        // Prime the slot so the fast path sees the two shared owners.
        SQObjectPtr value;
        auto *cache = p->MemberCacheAt(1);
        if(!cache || !sq_member_cache_fill(cache, v->Top(), p->_literals[0], value)) {
            sq_settop(v, top);
            return false;
        }
    }

    ReleaseWitness witness = {v, 0, nullptr};
    witness.push(); // r1
    if(second.op == _OP_JCMP) sq_pushinteger(v, input);
    else sq_push(v, -1); // r1 and r2 now share the last two references.
    sq_pushinteger(v, 0); // r3
    sq_pushinteger(v, 11); // r4
    const bool ok = SQ_SUCCEEDED(sq_call(v, 5, SQTrue, SQTrue)) &&
        sq_type(v->Top()) == sq_type(expected) && _rawval(v->Top()) == _rawval(expected) &&
        witness.calls == 1 && witness.next == p->_instructions + 2;
    sq_settop(v, top);
    return ok;
}

static bool check_release_order(SQVM *v)
{
    // GET moves the old r1 into temp_reg. JCMP replaces it before branching,
    // while EXISTS and PREPCALLK replace both temp_reg and the owner in r2.
    const SQInstruction get(_OP_GET, 1, 0, 3), less(_OP_JCMP, 1, 1, 2, CMP_L);
    if(!check_final_release(v, get, less, 1, SQInteger(1)) ||
       !check_final_release(v, get, less, 3, SQInteger(0)) ||
       !check_final_release(v, get, SQInstruction(_OP_EXISTS, 2, 0, 3), 0, true) ||
       !check_final_release(v, get, SQInstruction(_OP_PREPCALLK, 4, 0, 0, 2), 0, SQInteger(3))) return false;

    // An array iteration can drop the last reference in the index, the
    // element, or both together. Each hook must see the sequential PC.
    const SQInstruction step(_OP_FOREACH, 0, 1, 1);
    for(int reg = 1; reg <= 3; ++reg) {
        if(!check_final_release(v, SQInstruction(_OP_LOADINT, reg, 0), step, 0, SQInteger(1)))
            return false;
    }
    // Both destinations must be checked together before either is changed.
    const SQInstruction load(_OP_LOADINT, 3, 0);
    return check_final_release(v, load, SQInstruction(_OP_DMOVE, 1, 3, 2, 4), 0, SQInteger(11)) &&
        check_final_release(v, load, SQInstruction(_OP_DLOAD, 1, 0, 2, 1), 0, SQInteger(7));
}

// Read two fields from a row. An old owner can be released by LOADINT,
// by GET replacing the scratch value, or by both writes together.
static bool check_row_release(SQVM *v, int owner, int next, bool shareScratch = false)
{
    const SQInteger top = sq_gettop(v);
    SQObjectPtr proto(SQFunctionProto::Create(_ss(v), 8, 0, 7, 0, 0, 0, 0, 0));
    auto *p = _funcproto(proto);
    p->_stacksize = 7;
    p->_varparams = 0;
    p->_bgenerator = false;
    p->_instructions[0] = SQInstruction(_OP_GET, 6, 0, 3); // old r6 becomes temp_reg
    p->_instructions[1] = SQInstruction(_OP_FOREACH, 0, 5, 1);
    p->_instructions[2] = SQInstruction(_OP_POSTFOREACH, 0, 5, 1);
    p->_instructions[3] = SQInstruction(_OP_LOADINT, 4, 0);
    p->_instructions[4] = SQInstruction(_OP_GET, 4, 2, 4);
    p->_instructions[5] = SQInstruction(_OP_LOADINT, 5, 1);
    p->_instructions[6] = SQInstruction(_OP_GET, 5, 2, 5);
    p->_instructions[7] = SQInstruction(_OP_RETURN, 1, 5);
    v->Push(SQClosure::Create(_ss(v), p, _table(v->_roottable)->GetWeakRef(OT_TABLE)));
    sq_newarray(v, 0);
    sq_newarray(v, 0);
    sq_pushinteger(v, 17);
    sq_arrayappend(v, -2);
    sq_pushinteger(v, 29);
    sq_arrayappend(v, -2);
    sq_arrayappend(v, -2);
    sq_pushnull(v);
    sq_pushnull(v);
    sq_pushinteger(v, 0);
    ReleaseWitness witness = {v, 0, nullptr};
    for(int reg = 4; reg <= 6; ++reg) {
        if(owner == reg) witness.push();
        else if(shareScratch && reg == 6) sq_push(v, -2); // second reference to r4
        else sq_pushnull(v);
    }
    const bool ok = SQ_SUCCEEDED(sq_call(v, 7, SQTrue, SQTrue)) &&
        sq_type(v->Top()) == OT_INTEGER && _integer(v->Top()) == 29 &&
        witness.calls == 1 && witness.next == p->_instructions + next;
    sq_settop(v, top);
    return ok;
}

static int direct_reads, framed_reads;

static SQInteger read_integer()
{
    ++direct_reads;
    return 41;
}

static SQInteger framed_integer(HSQUIRRELVM v)
{
    ++framed_reads;
    SQInteger capture;
    if(sq_gettop(v) != 2 || SQ_FAILED(sq_getinteger(v, 2, &capture)))
        return sq_throwerror(v, _SC("expected one capture"));
    sq_pushinteger(v, capture);
    return 1;
}

static bool check_integer_getter(SQVM *v)
{
    const SQInteger top = sq_gettop(v);
    const SQChar *src = _SC("return function(read) { local n = read(); return n+1 }");
    if(SQ_FAILED(sq_compilebuffer(v, src, scstrlen(src), _SC("getter"), SQTrue))) return false;
    sq_pushroottable(v);
    if(SQ_FAILED(sq_call(v, 1, SQTrue, SQTrue))) return false;
    sq_remove(v, -2);
    const auto *p = _closure(v->Top())->_function;
    SQInteger base = -1;
    for(SQInteger i = 0; i < p->_ninstructions; ++i)
        if(p->_instructions[i].op == _OP_CALL) base = p->_instructions[i]._arg2;
    if(base < 2) return false;

    static SQNativeClosure::IntegerGetter getter = read_integer;
    auto push_getter = [v]() {
        sq_pushinteger(v, 41);
        sq_newclosure(v, framed_integer, 1);
        _nativeclosure(v->Top())->SetIntegerGetter(&getter);
    };
    auto check = [=](SQInteger expected, int direct, int framed, int sentinel = 0) {
        direct_reads = framed_reads = 0;
        const int before = releases;
        sq_push(v, top+1);
        sq_pushroottable(v);
        sq_push(v, -3);
        if(sentinel) {
            // A hook in the capture, result or LeaveFrame cleanup slot
            // must run exactly once, with the ordinary native frame.
            const SQInteger index = v->_top - 2 + base + sentinel;
            if(index >= (SQInteger)v->_stack.size() || sq_type(v->_stack[index]) != OT_NULL) return false;
            sq_newuserdata(v, 1);
            sq_setreleasehook(v, -1, count_release);
            _Swap(v->_stack[index], v->Top());
            sq_pop(v, 1);
        }
        if(SQ_FAILED(sq_call(v, 2, SQTrue, SQTrue))) return false;
        SQInteger n;
        bool ok = SQ_SUCCEEDED(sq_getinteger(v, -1, &n)) && n == expected &&
            direct_reads == direct && framed_reads == framed && releases == before + !!sentinel;
        sq_pop(v, 2);
        return ok;
    };

    push_getter();
    // With enough live registers the captured value and pushed result
    // survive LeaveFrame. The following live slot must remain untouched.
    auto *callee = _nativeclosure(v->Top());
    SQInteger start = v->_top;
    sq_pushroottable(v);
    sq_pushnull(v);
    sq_pushnull(v);
    sq_pushinteger(v, 87);
    SQObjectPtr value;
    bool suspend = true, tailcall = true;
    if(!v->CallNative(callee, 1, start, value, -1, suspend, tailcall) || suspend || tailcall ||
       v->_top != start + 4 || sq_type(value) != OT_INTEGER || _integer(value) != 41 ||
       sq_type(v->_stack[start+1]) != OT_INTEGER || _integer(v->_stack[start+1]) != 41 ||
       sq_type(v->_stack[start+2]) != OT_INTEGER || _integer(v->_stack[start+2]) != 41 ||
       sq_type(v->_stack[start+3]) != OT_INTEGER || _integer(v->_stack[start+3]) != 87)
        return false;
    sq_pop(v, 4);
    if(!check(42,1,0)) return false;
    for(int slot = 1; slot <= 3; ++slot) if(!check(42,0,1,slot)) return false;
    sq_setnativedebughook(v, [](HSQUIRRELVM,SQInteger,const SQChar *,SQInteger,const SQChar *) {});
    bool debug = check(42,0,1);
    sq_setnativedebughook(v, NULL);
    if(!debug || !check(42,1,0)) return false;
    sq_pushroottable(v);
    if(SQ_FAILED(sq_bindenv(v, -2)) || !check(42,0,1)) return false;
    sq_pop(v, 1);
    sq_pushinteger(v, 17);
    if(SQ_FAILED(sq_setfreevariable(v, -2, 0)) || !check(18,0,1)) return false;
    push_getter();
    if(SQ_FAILED(sq_setparamscheck(v, 1, _SC("."))) || !check(42,0,1)) return false;
    push_getter();
    if(SQ_FAILED(sq_setnativeleaf(v, -1, leaf_length, NULL)) || !check(72,0,0)) return false;
    sq_settop(v, top);
    return true;
}

static bool check_block_reuse()
{
    SQSmallBlocks pool, other;
    if(SQSmallBlocks::Capacity(1) != 16 || SQSmallBlocks::Capacity(16) != 16 ||
       SQSmallBlocks::Capacity(17) != 32 || SQSmallBlocks::Capacity(640) != 640 ||
       SQSmallBlocks::Capacity(641) != 641 || SQSmallBlocks::Capacity(1279) != 1279 ||
       SQSmallBlocks::Capacity(1280) != 1280 || SQSmallBlocks::Capacity(1281) != 1281 ||
       SQSmallBlocks::Capacity(~SQUnsignedInteger(0)) != ~SQUnsignedInteger(0))
        return false;
    void *first = pool.Take(1);
    pool.Put(first, 1);
    void *separate = other.Take(16);
    void *same = pool.Take(16);
    bool ok = first == same && same != separate;
    other.Put(separate, 16);
    pool.Put(same, 16);
    // Each larger class is an exact size. Keep the first allocation alive
    // in the cache while probing the next class and a second shared state.
    for (SQUnsignedInteger bytes = 768; bytes <= 1280; bytes += 128) {
        void *block = pool.Take(bytes);
        pool.Put(block, bytes);
        void *neighbor = pool.Take(bytes - 1);
        void *independent = other.Take(bytes);
        void *again = pool.Take(bytes);
        ok = ok && again == block && again != neighbor && again != independent;
        pool.Put(again, bytes);
        pool.Put(neighbor, bytes - 1);
        other.Put(independent, bytes);
    }
    // Cross both the cache depth and capacity limits. Write the full
    // requested size after recycling to catch undersized blocks under ASan.
    for(SQUnsignedInteger size = 1; size <= 1281; ++size) {
        unsigned char *slots[40];
        for(unsigned i = 0; i < 40; ++i) {
            slots[i] = (unsigned char *)pool.Take(size);
            memset(slots[i], i, size);
        }
        for(unsigned i = 0; i < 40; ++i) {
            ok = ok && slots[i][0] == i && slots[i][size - 1] == i;
            pool.Put(slots[i], size);
        }
    }
    return ok;
}

// Reserve from a native callback while several Squirrel frames have open
// captures. Force enough growth to exercise relocation on ordinary heaps.
static SQInteger reserve_from_callback(HSQUIRRELVM v)
{
    SQInteger slots;
    if(SQ_FAILED(sq_getinteger(v, 2, &slots)) || !v->_openouters ||
       SQ_FAILED(sq_reservestack(v, slots))) return sq_throwerror(v, _SC("reserve failed"));
    bool valid = v->Registers() == v->_stack._vals + v->_stackbase;
    for(auto *p = v->_openouters; p; p = p->_next) {
        if(p->_valptr != &v->_stack[p->_idx]) {
            valid = false;
            // Keep the scope safe to unwind even if the check fails.
            p->_valptr = &v->_stack[p->_idx];
        }
    }
    sq_pushbool(v, valid);
    return 1;
}

static bool check_stack_growth(SQVM *v)
{
    SQInteger top = sq_gettop(v);
    const SQChar *source = _SC(R"SQ(
        local reserve = vargv[0]
        local total = 0
        function nestedGrowth(depth, reserve, bump) {
            local n = depth
            local read = function() { return n }
            if(depth) {
                local result = nestedGrowth(depth-1, reserve, bump)
                if(read()!=depth || result!=depth-1) throw "return into wrong frame"
            } else {
                if(!reserve(32768) || !reserve(1)) throw "reserve or reuse"
                bump(2)
                try {
                    if(!reserve(131072)) throw "second relocation"
                    n = 7
                    throw 10
                } catch(e) {
                    if(e!=10 || read()!=7) throw "unwind after resize"
                    n = 0
                    bump(e)
                }
            }
            return read()
        }
        local bump = function(by) { total+=by }
        local result = nestedGrowth(24, reserve, bump)
        if(result!=24 || total!=12) throw "outer write lost"
        return result+total
    )SQ");
    if(SQ_FAILED(sq_compilebuffer(v, source, scstrlen(source), _SC("stack-growth"), SQTrue))) return false;
    sq_pushroottable(v);
    sq_newclosure(v, reserve_from_callback, 0);
    if(SQ_FAILED(sq_call(v, 2, SQTrue, SQTrue))) return false;
    SQInteger answer;
    bool ok = SQ_SUCCEEDED(sq_getinteger(v, -1, &answer)) && answer == 36 &&
        !v->_openouters && v->Registers() == v->_stack._vals + v->_stackbase;
    sq_settop(v, top);
    return ok;
}

// An embedder can also grow an idle stack between suspend and wakeup.
static bool check_suspended_growth(SQVM *root)
{
    SQVM *v = sq_newthread(root, 64);
    const SQChar *src = _SC(R"SQ(
        local n = 5
        local add = function(delta) { n+=delta }
        local delta = suspend(n)
        add(delta)
        return n
    )SQ");
    if(SQ_FAILED(sq_compilebuffer(v, src, scstrlen(src), _SC("suspended-growth"), SQTrue))) return false;
    sq_pushroottable(v);
    if(SQ_FAILED(sq_call(v, 1, SQTrue, SQTrue)) || !v->_suspended || !v->_openouters) return false;
    SQInteger result;
    if(SQ_FAILED(sq_getinteger(v, -1, &result)) || result != 5) return false;
    sq_pop(v, 1);
    if(SQ_FAILED(sq_reservestack(v, 65536))) return false;
    sq_pushinteger(v, 32);
    bool ok = SQ_SUCCEEDED(sq_wakeupvm(v, SQTrue, SQTrue, SQTrue, SQFalse)) &&
        SQ_SUCCEEDED(sq_getinteger(v, -1, &result)) && result == 37 &&
        !v->_suspended && !v->_openouters && v->Registers() == v->_stack._vals;
    sq_pop(root, 1);
    return ok;
}

static bool check_child_stacks()
{
    const int slots = SQSharedState::ChildStackSlots;
    const int limit = SQSharedState::MaxSpareStacks;
    SQVM *root = sq_open(64);
    SQVM *other = sq_open(64);
    for(int i = 0; i < limit + 3; ++i) {
        SQVM *child = sq_newthread(root, slots);
        sq_pushinteger(child, i);
        // PopGet leaves a reference outside the visible stack.
        sq_settop(child, slots - 1);
        sq_newuserdata(child, 8);
        sq_setreleasehook(child, -1, count_release);
        child->PopGet();
        sq_setforeignptr(child, root);
    }
    sq_settop(root, 0);
    bool ok = releases == limit + 3 && _ss(root)->_spare_count == limit &&
              _ss(other)->_spare_count == 0;
    SQVM *small = sq_newthread(root, 64);
    ok = ok && small->_stack.size() == 64 && _ss(root)->_spare_count == limit;
    for(int i = 0; i < limit; ++i) {
        SQVM *child = sq_newthread(root, slots);
        ok = ok && sq_gettop(child) == 0 && !sq_getforeignptr(child) &&
             child->_stack.size() == slots && _ss(root)->_spare_count == unsigned(limit - i - 1);
        for(int j = 0; j < slots; ++j)
            ok = ok && sq_type(child->_stack[j]) == OT_NULL;
        sq_pushinteger(child, i);
    }
    sq_close(other);
    sq_close(root);
    return ok && releases == limit + 3;
}

// A native closure must keep its captured instance alive. Reusing storage
// after the last reference drops must never revive a weak reference, retain
// the previous release hook or alias the inline user data of a clone.
static bool check_native_storage(SQVM *v)
{
    const SQInteger top = sq_gettop(v);
    const int before = releases;
    const SQInteger sizes[] = {0, 7, 641, 1281};
    const int rounds = 80;
    for(SQInteger size : sizes) {
        if(SQ_FAILED(sq_newclass(v, SQFalse)) ||
           SQ_FAILED(sq_setclassudsize(v, -1, size))) return false;
        for(int i = 0; i < rounds; ++i) {
            SQUserPointer data = nullptr, copy = nullptr;
            if(SQ_FAILED(sq_createinstance(v, -1)) || sq_getreleasehook(v, -1) ||
               SQ_FAILED(sq_getinstanceup(v, -1, &data, nullptr, SQTrue)) ||
               bool(data) != bool(size)) return false;
            if(size) memset(data, i, size);
            if(SQ_FAILED(sq_clone(v, -1)) ||
               SQ_FAILED(sq_getinstanceup(v, -1, &copy, nullptr, SQTrue))) return false;
            if(size) {
                if(!copy || data == copy) return false;
                memset(copy, i+1, size);
                if(((unsigned char *)data)[size-1] != i) return false;
            }
            sq_poptop(v);
            sq_setreleasehook(v, -1, count_release);
            sq_weakref(v, -1);
            sq_push(v, -2);
            sq_newclosure(v, replacement_length, 1);
            sq_remove(v, -3); // class, weak instance, closure
            int initial = releases;
            if(SQ_FAILED(sq_getweakrefval(v, -2)) || sq_gettype(v, -1) != OT_INSTANCE)
                return false;
            sq_pop(v, 2); // release last owner
            if(releases != initial + 1 || SQ_FAILED(sq_getweakrefval(v, -1)) ||
               sq_gettype(v, -1) != OT_NULL) return false;
            sq_pop(v, 2);
        }
        sq_poptop(v);
    }
    return releases == before + rounds * int(sizeof(sizes) / sizeof(*sizes)) && sq_gettop(v) == top;
}

static bool check_split_storage(SQVM *v)
{
    const SQInteger top = sq_gettop(v);
    const SQChar *source = _SC(R"(return array(4096, "field").join("\0").split("\0"))");
    if(SQ_FAILED(sq_compilebuffer(v, source, scstrlen(source), _SC("split-storage"), SQTrue)))
        return false;
    sq_pushroottable(v);
    bool ok = SQ_SUCCEEDED(sq_call(v, 1, SQTrue, SQTrue)) && sq_gettype(v, -1) == OT_ARRAY;
    if(ok) {
        auto *parts = _array(stack_get(v, -1));
        SQUnsignedInteger privateBytes = 0;
        ok = parts->Size() == 4096;
        for(SQInteger i = 0; ok && i < parts->Size(); ++i) {
            const auto &item = parts->_values[i];
            ok = sq_type(item) == OT_STRING && _string(item)->_len == 5;
            if(ok && !_string(item)->_instringtable)
                privateBytes += sizeof(SQString) + sq_rsl(_string(item)->_alloclen);
        }
        // Exercise both the cheap slices and the shared tail. Counting
        // storage directly avoids relying on allocator-specific RSS.
        ok = ok && privateBytes > 0 && privateBytes <= 2048;
    }
    sq_settop(v, top);
    return ok;
}

int main()
{
    int failures = 0;
    if(!check_block_reuse()) {
        puts("FAIL: small blocks must be isolated, reusable and large enough");
        ++failures;
    }
    if(!check_frame_cleanup()) {
        puts("FAIL: frame cleanup must survive stack growth during final release");
        ++failures;
    }
    if(!check_child_stacks()) {
        puts("FAIL: child stacks must be cleared, bounded and local to their VM");
        ++failures;
    }
    for(int enabled = 0; enabled < 2; ++enabled) {
        SQVM *v = sq_open(64);
        if(!check_native_storage(v)) {
            puts("FAIL: captured instances and native closure ownership");
            ++failures;
            sq_close(v);
            continue;
        }
#ifdef SQ_ENABLE_JIT
        sqjit_context(v->_sharedstate).enabled = enabled != 0;
        sqjit_context(v->_sharedstate).threshold = 1;
        sqjit_observe_enable(v);
#endif
        if(!check_split_storage(v)) {
            puts("FAIL: repeated split fields must have bounded private storage");
            ++failures;
        }
        const SQChar *source = _SC(R"SQ(
            function check(c, message) { if(!c) throw message }
            class First { field = 1 }
            class Last { extra = false; field = 2 }
            function readField(x) { return x.field }
            local a = First(), b = Last()
            for(local i = 0; i < 8; i++) {
                check(readField(a) == 1 && readField(a) == 1 && readField(b) == 2 &&
                      readField({field = 3}) == 3, "field hint belongs to the class")
            }
            function saveWeak(x) {
                local referent = {}
                x.field = referent.weakref()
                check(readField(x) == referent && readField(x) == referent, "weak field read")
            }
            saveWeak(a)
            check(readField(a) == null, "expired weak field read")
            local items = [1, 2]
            local iterated = 0
            foreach (i, value in items) {
                if(i == 0) {
                    items[1] = 7
                    items.append(4)
                }
                iterated += (i + 1) * value
                i = value = 100
            }
            check(iterated == 27, "foreach cursor and live array contents")
            local owner = {}
            local refs = [owner.weakref()]
            foreach (item in refs) check(item == owner, "live weak array item")
            owner = null
            collectgarbage()
            foreach (item in refs) check(item == null, "dead weak array item")
            function sizeOf(s) { local n = s.len(); return n }
            check(sizeOf("abc") == 3 && sizeOf([]) == 0 && sizeOf([1,2]) == 2 &&
                  sizeOf({len=function(){return 7}}) == 7, "polymorphic length call")
            local wrong = false
            try { "abc".len(7) } catch (_) { wrong = true }
            check(wrong, "only fuse zero-argument length calls")
            foreach(value in [0, -7, 9223372036854775807])
                check(typeof value=="integer", "cached integer type name");
            foreach(value in [0.0, -0.0, 1.25, 1.0/0.0, 0.0/0.0])
                check(typeof value=="float", "cached float type name");
            local typeCalls=0;
            class TypeProbe {
                function _typeof() { typeCalls++; return "custom" }
            }
            check(typeof TypeProbe()=="custom" && typeCalls==1, "typeof metamethod preserved");
            foreach(pair in [[null,"null"],[true,"bool"],["s","string"],
                             [[],"array"],[{},"table"],[function(){},"function"]])
                check(typeof pair[0]==pair[1], "other type names preserved");
            function remainder(a,b) { return a%b }
            function compound(a,b) { a%=b; return a }
            foreach(f in [remainder,compound]) {
                check(f(17,5)==2 && f(-17,5)==-2 && f(17,-5)==2, "signed remainder");
                local caught=false;
                try { f(19,0) } catch(e) { caught=true }
                check(caught, "integer remainder must propagate division-by-zero errors");
                caught=false; try { f(19,"bad") } catch(e) { caught=true }
                check(caught, "remainder must propagate invalid operand errors");
                local minimum=-9223372036854775807-1;
                check(f(minimum,-1)==0 && f(minimum,3)==-2, "full-width minimum remainder");
                check(f(9223372036854775807,17)==8, "full-width maximum remainder");
                check(f(17.5,5)==2.5 && f(-17,5.5)==-0.5, "mixed floating remainder");
            }
            function loop_remainder(a,b,n) { local s=0; for(local i=0;i<n;i++) s+=a%b; return s }
            check(loop_remainder(17,5,20)==40 && loop_remainder(-17,5,20)==-40,
                "dynamic divisor in a native loop");
            class Modular {
                function _modulo(other) { return other+100 }
            }
            check(remainder(Modular(),7)==107, "overloaded remainder fallback");
            function read(a,k) { return a[k] }
            function write(a,k,v) { return a[k]=v }
            local a=[11,22,33];
            for(local j=0;j<8;j++) {
                check(read(a,1)==22 && read(a,1.9)==22, "integer and float array indices");
                check(write(a,0,41)==41 && a[0]==41, "array write result");
            }
            foreach(k in [-1,3,9223372036854775807]) {
                local caught=false; try { read(a,k) } catch(e) { caught=true }
                check(caught, "read bounds fallback");
                caught=false; try { write(a,k,99) } catch(e) { caught=true }
                check(caught && a[2]==33, "write bounds fallback");
            }
            local owner=[7]; a[0]=owner.weakref();
            check(read(a,0)==owner, "array reads dereference weakrefs");
            function dead_reference() { local value=[7]; return value.weakref() }
            a[0]=dead_reference(); check(read(a,0)==null, "dead array weakref");
            a[0]=a; check(read(a,0)==a, "array receiver aliases its value"); a[0]=null;
            local delegate={field=7}, t={}; t.setdelegate(delegate);
            check(write(t,"field",13)==13 && delegate.field==13, "delegated setter");
            local calls=0;
            local proxy={}; proxy.setdelegate({
                _get=function(k) { calls++; return k.len() },
                _set=function(k,v) { calls+=v }
            });
            check(read(proxy,"abc")==3, "get metamethod");
            check(write(proxy,"abc",4)==4 && calls==5, "set metamethod");
            class Record {
                count=0; writes=0;
                function _set(k,v) { this.writes+=v }
            }
            local record=Record();
            check(write(record,"count",9)==9 && record.count==9 && record.writes==0,
                "existing instance fields bypass _set");
            write(record,"missing",3); check(record.writes==3, "missing instance fields use _set");

            // Integer boundary, bitwise, logical, and IEEE 754 float edge cases
            local imin=-9223372036854775807-1, imax=9223372036854775807;
            check(imin < imax && imin <= imin && imax > imin && imax >= imax, "int64 min/max compare");
            check((imin <=> imax) == -1 && (imax <=> imin) == 1 && (imin <=> imin) == 0, "int64 3way compare");
            check((imin & 1) == 0 && (imax & 1) == 1 && (0xF0 | 0x0F) == 0xFF && (0xFF ^ 0x0F) == 0xF0, "bitwise ops");
            check((1 << 3) == 8 && (-8 >> 1) == -4 && (-1 >>> 60) == 15 && (~0) == -1, "shift and bnot");
            check(!0 && !false && !null && !0.0 && !(-0.0) && !(!1) && !(!true) && !(!"a"), "logical not");
            local nan = 0.0 / 0.0, inf = 1.0 / 0.0, ninf = -1.0 / 0.0;
            check(nan != nan && !(nan == nan), "NaN equality");
            // Squirrel ObjCmp orders NaN > non-NaN (res = (a < b) ? -1 : 1)
            check(!(nan < 0.0) && (nan > 0.0) && !(nan <= 0.0) && (nan >= 0.0), "NaN Squirrel ObjCmp relational");
            check(-0.0 == 0.0 && !(-0.0 != 0.0) && !(-0.0 < 0.0), "signed zero");
            check(ninf < 0.0 && 0.0 < inf && ninf < inf, "infinity ordering");

            // Compound arithmetic on locals and fields
            local ca = 10; ca += 5; ca -= 3; ca *= 4; ca /= 6; ca %= 5;
            check(ca == 3, "compound arithmetic");

            // Uninterned strings (from slice/tolower/toupper/join/split) as keys, in ==, and in switch
            local u_slice = "xxhelloyy".slice(2, 7);
            local u_lower = "HELLO".tolower();
            local u_upper = "hello".toupper();
            check(u_slice == "hello" && u_lower == "hello" && u_slice == u_lower, "uninterned equality");
            check(u_upper == "HELLO" && u_slice != u_upper, "uninterned inequality");
            local stbl = {};
            stbl[u_slice] <- 111;
            check(stbl["hello"] == 111 && stbl[u_lower] == 111, "uninterned string table key lookup");
            stbl["world"] <- 222;
            local u_world = "WORLD".tolower();
            check(stbl[u_world] == 222, "literal key lookup via uninterned string");
            local sw_hit = 0;
            switch(u_lower) {
                case "nope": sw_hit = 1; break;
                case "hello": sw_hit = 2; break;
                default: sw_hit = 3; break;
            }
            check(sw_hit == 2, "switch on uninterned string");
            check("abcdef".slice(-3) == "def" && "abcdef".slice(1, -1) == "bcde", "negative slice");
            check("ababa".find("ba") == 1 && "ababa".find("ba", 2) == 3 && "ababa".find("zz") == null, "string find");
            check("abc"[0] == 'a' && "abc"[2] == 'c', "string byte indexing");
            local scaught = false; try { "abc".slice(3, 1) } catch(e) { scaught = true }
            check(scaught, "inverted slice throws");
        )SQ");
        bool ok = SQ_SUCCEEDED(sq_compilebuffer(v, source, scstrlen(source), _SC("vm-hotpaths"), SQTrue));
        if(ok) { sq_pushroottable(v); ok = SQ_SUCCEEDED(sq_call(v, 1, SQFalse, SQTrue)); }
        if(!ok) {
            sq_getlasterror(v); const SQChar *error = NULL;
            if(SQ_SUCCEEDED(sq_getstring(v, -1, &error))) scprintf(_SC("FAIL: %s\n"), error);
            ++failures;
        }
#if defined(SQ_ENABLE_JIT) && SQJIT_HAS_X64_NATIVE
        if(enabled && ok) {
            SQObjectPtr callee;
            if(_table(v->_roottable)->Get(SQObjectPtr(SQString::Create(v->_sharedstate, _SC("remainder"))), callee)) {
                SQJitObservation observation = {};
                sqjit_observe_proto(_closure(callee)->_function, observation);
                if(!observation.frame.successes || !observation.direct.successes) {
                    puts("FAIL: dynamic remainder must exercise frame and direct native entries");
                    ++failures;
                }
            }
            else ++failures;
        }
#endif
        if(!check_debug_lines(v, false) || !check_debug_lines(v, true)) {
            puts("FAIL: function and stack lines with and without source records");
            ++failures;
        }
        if(!check_release_order(v)) {
            puts("FAIL: comparison and paired writes must release each owner once at the writing instruction");
            ++failures;
        }
        if(!check_row_release(v, 4, 4) || !check_row_release(v, 5, 6) ||
           !check_row_release(v, 6, 5) || !check_row_release(v, 4, 5, true)) {
            puts("FAIL: array row reads must preserve release order");
            ++failures;
        }
        if(!check_stack_growth(v) || !check_suspended_growth(v)) {
            puts("FAIL: native stack reservation must preserve open captures and frame registers");
            ++failures;
        }
        if(!check_integer_getter(v)) {
            puts("FAIL: direct native getter and frame fallbacks");
            ++failures;
        }
        if(!check_native_captures(v)) {
            puts("FAIL: cloned native captures must keep independent storage and order");
            ++failures;
        }
        if(!check_changed_params(v)) {
            puts("FAIL: array push must respect a changed parameter mask");
            ++failures;
        }
        if(!check_split_delegate(v)) {
            puts("FAIL: split must resolve the current string delegate");
            ++failures;
        }
        if(!check_bound_array_delegate(v)) {
            puts("FAIL: warmed array length must use the bound receiver");
            ++failures;
        }
        if(!check_case_delegate(v)) {
            puts("FAIL: case conversion must resolve the current string delegate");
            ++failures;
        }
        if(!check_live_string_delegate(v)) {
            puts("FAIL: length must resolve the current string delegate");
            ++failures;
        }
        sq_close(v);
    }
    return failures ? 1 : 0;
}
