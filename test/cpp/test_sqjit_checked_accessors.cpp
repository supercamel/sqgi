#include "sqpcheader.h"
#include "sqvm.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqtable.h"
#include "sqstring.h"
#include "sqclass.h"
#include "jit/sqjit.h"
#include "jit/sqjit_backend.h"
#include "jit/sqjit_context.h"
#include "jit/sqjit_observe.h"
#include "jit/sqjit_write_log.h"
#include <cstdio>

static int failures=0, releases=0;
#define CHECK(c) do { if(!(c)) { std::fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#c); ++failures; } } while(0)

static bool run(SQVM *v,const char *source) {
    SQInteger top=sq_gettop(v);
    bool ok=SQ_SUCCEEDED(sq_compilebuffer(v,source,scstrlen(source),"checked-accessors",SQTrue));
    if(ok) {sq_pushroottable(v);ok=SQ_SUCCEEDED(sq_call(v,1,SQFalse,SQFalse));}
    if(!ok) {sq_getlasterror(v);const SQChar *message=nullptr;if(SQ_SUCCEEDED(sq_getstring(v,-1,&message)))std::fprintf(stderr,"%s\n",message);}
    sq_settop(v,top);return ok;
}

static SQObjectPtr named(SQVM *v,const char *name) {
    SQObjectPtr value;
    _table(v->_roottable)->Get(SQObjectPtr(SQString::Create(v->_sharedstate,name)),value);
    return value;
}

static SQInteger short_length(HSQUIRRELVM v) {sq_pushinteger(v,1);return 1;}
static SQInteger release_hook(SQUserPointer,SQInteger) {++releases;return 0;}

static void test_specialize_regressions() {
    for(bool enabled:{false,true}) {
        SQVM *v=sq_open(1024);
        sq_enabledebuginfo(v,SQTrue);
        SQJitContext &ctx=sqjit_context(v->_sharedstate);
        ctx.enabled=enabled;ctx.threshold=2;
        bool ok=run(v,R"SQ(
class Box {
    arr = null;
    other = null;
    constructor(a) { arr = a; other = 0; }
    function count() { return arr.len(); }
    function neg_set(v) { arr[-1] = v; }
    function alias_set(v) {
        local a = arr;
        arr = v;
        a[0] = v;
    }
    function multi_set(v, i) {
        other = v;
        arr[i] = v;
    }
    function self_idx(i) {
        i = arr;
        return i[i];
    }
}
function fake_abs(x) {
    x = 0;
    return x < x ? -x : x;
}
function real_abs(x) {
    return x < 0 ? -x : x;
}

box <- Box([10, 20, 30]);
count_fn <- Box.count;

// Warm up count(), real_abs(), fake_abs(), multi_set()
for(local n = 0; n < 10; n++) {
    if(box.count() != 3) throw "count";
    if(real_abs(-5) != 5 || real_abs(5) != 5) throw "real_abs";
    if(fake_abs(-5) != 0) throw "fake_abs";
    box.multi_set(n, 0);
    if(box.other != n || box.arr[0] != n) throw "multi_set";
}

// 1. Negative constant array index must throw and NOT overwrite box.arr
for(local n = 0; n < 5; n++) {
    local threw = false;
    try { box.neg_set(999); } catch(e) { threw = true; }
    if(!threw) throw "neg_set did not throw";
    if(typeof box.arr != "array") throw "neg_set overwrote box.arr!";
}

// 2. Stale field alias must mutate the saved array, not re-read box.arr
for(local n = 0; n < 5; n++) {
    local orig = [1, 2];
    box.arr = orig;
    box.alias_set(77);
    if(box.arr != 77) throw "alias_set box.arr";
    if(orig[0] != 77) throw "alias_set orig[0]";
}

// 3. Self-indexed parameter overwrite must throw (indexing array by array), not return arr[i]
box.arr = [10, 20, 30];
for(local n = 0; n < 5; n++) {
    local threw = false;
    try { box.self_idx(1); } catch(e) { threw = true; }
    if(!threw) throw "self_idx did not throw";
}

// 4. real_abs(INT64_MIN) wraps identically to interpreter without UB
local imin = -9223372036854775807 - 1;
if(real_abs(imin) != imin) throw "real_abs(INT64_MIN)";
)SQ");
        CHECK(ok);
        if(ok && enabled) {
            // 5. SQ_JIT_NATIVE_FIELD_ARRAY_LEN_ACCESSOR must respect array.len override
            SQObjectPtr count_fn = named(v, "count_fn");
            auto proto = _closure(count_fn)->_function;
            if(proto->_jit && proto->_jit->_entry &&
                proto->_jit->_entry->_native_kind == SQ_JIT_NATIVE_FIELD_ARRAY_LEN_ACCESSOR) {
                auto entry = (SQJitNativeObjectFn)proto->_jit->_entry->_code.Entry();
                SQObjectPtr args[] = {named(v, "box")}, out;
                SQJitExecutionScope scope(ctx, v);
                CHECK(entry(args, &out, _closure(count_fn)) == SQ_JIT_NATIVE_RETURNED && _integer(out) == 3);
                SQObjectPtr original = v->_sharedstate->_array_len_closure;
                sq_newclosure(v, short_length, 0);
                HSQOBJECT replacement;
                sq_getstackobj(v, -1, &replacement);
                v->_sharedstate->_array_len_closure = replacement;
                sq_pop(v, 1);
                CHECK(entry(args, &out, _closure(count_fn)) == SQ_JIT_NATIVE_GUARD_FAILED);
                v->_sharedstate->_array_len_closure = original;
            }
            // 6. Non-transactional multi-setter: if setter 1 fails guard, setter 0 must NOT have mutated box.other
            SQObjectPtr multi_fn;
            _class(named(v, "Box"))->Get(SQObjectPtr(SQString::Create(v->_sharedstate, "multi_set")), multi_fn);
            auto mproto = _closure(multi_fn)->_function;
            if(mproto->_jit && mproto->_jit->_entry &&
                mproto->_jit->_entry->_native_kind == SQ_JIT_NATIVE_SETTER) {
                auto entry = (SQJitNativeObjectFn)mproto->_jit->_entry->_code.Entry();
                SQObjectPtr box_obj = named(v, "box");
                SQObjectPtr before_other;
                _instance(box_obj)->Get(SQObjectPtr(SQString::Create(v->_sharedstate, "other")), before_other);
                SQObjectPtr args[] = {box_obj, SQObjectPtr(SQInteger(12345)), SQObjectPtr(SQInteger(99))}, out;
                SQJitExecutionScope scope(ctx, v);
                CHECK(entry(args, &out, _closure(multi_fn)) == SQ_JIT_NATIVE_GUARD_FAILED);
                SQObjectPtr after_other;
                _instance(box_obj)->Get(SQObjectPtr(SQString::Create(v->_sharedstate, "other")), after_other);
                CHECK(_integer(after_other) == _integer(before_other));
            }
            // 7. Checked array float setter (_set with typeof/bounds check and tofloat)
            CHECK(run(v, R"SQ(
class Vec {
    data = null;
    constructor(a) { data = a; }
    function _get(i) { if(typeof i != "integer") throw null; if(i < 0 || i >= data.len()) throw "idx"; return data[i]; }
    function _set(i, v) { if(typeof i != "integer" || i < 0 || i >= data.len()) throw "idx"; data[i] = v.tofloat(); }
}
class Power {
    source_cell_voltage = null;
    nominal_cell_voltage = 3.7;
    function sourceVoltage() { return source_cell_voltage == null ? nominal_cell_voltage : source_cell_voltage; }
}
function safe_div(a, b, fallback = 0.0) { return b > 0.0 ? (a / b) : fallback; }
vec <- Vec([1.0, 2.0, 3.0]);
pwr <- Power();
for(local n = 0; n < 10; n++) {
    vec[1] = n;
    if(typeof vec[1] != "float" || vec[1] != n.tofloat()) throw "vec_set";
    if(pwr.sourceVoltage() != 3.7) throw "pwr_null";
    if(safe_div(10.0, 2.0) != 5.0 || safe_div(10.0, 0.0) != 0.0 || safe_div(10.0, 0.0, 9.0) != 9.0) throw "safe_div";
}
pwr.source_cell_voltage = 4.1;
if(pwr.sourceVoltage() != 4.1) throw "pwr_val";
local caught = false;
try { vec[5] = 1.0; } catch(e) { caught = (e == "idx"); }
if(!caught) throw "vec_oob";
)SQ"));
            SQObjectPtr vset = _class(named(v, "Vec"))->_metamethods[MT_SET];
            auto vp = _closure(vset)->_function;
            CHECK(vp->_jit && vp->_jit->_entry &&
                vp->_jit->_entry->_native_kind == SQ_JIT_NATIVE_FIELD_ARRAY_CHECKED_FLOAT_SETTER);
        }
        sq_close(v);
    }
}

static void test_cursor_ownership() {
    SQVM *v = sq_open(128);
    auto &ctx = sqjit_context(v->_sharedstate);
    ctx.enabled = true;
    ctx.threshold = 1;
    bool ok = run(v, R"(
        class Reader {
            limit = 10
            pos = 0
            function move(n) {
                if (n < 0 || n > limit - pos) throw "bounds"
                pos += n
            }
        }
        reader <- Reader()
        moveFn <- Reader.move
        reader.move(0)
    )");
    CHECK(ok);
    if(ok) {
        SQObjectPtr method = named(v, "moveFn");
        auto cl = _closure(method);
        auto jit = cl->_function->_jit;
        auto native = jit ? jit->_entry : nullptr;
        CHECK(native && native->_native_kind == SQ_JIT_NATIVE_BYTE_CURSOR);
        if(native) {
            SQObjectPtr out;
            {
                SQObjectPtr local_args[5] = {named(v, "reader"), SQObjectPtr(SQInteger(1))};
                CHECK(!sqjit_try_execute_closure(v, cl, local_args, 2, out, 4));
            }
            SQInteger saved_top = v->_top;
            sq_reservestack(v, 32);
            SQInteger base = v->_top;
            v->_top = base + 5;
            SQObjectPtr *args = &v->_stack._vals[base];
            args[0] = named(v, "reader");
            args[1] = SQObjectPtr(SQInteger(1));
            SQJitExecutionScope active(ctx, v);
            auto call = (SQJitNativeObjectFn)native->_code.Entry();
            {
                SQJitWriteLog parent(16, sq_vm_malloc, &ctx);
                CHECK(call(args, &out, cl) == SQ_JIT_NATIVE_GUARD_FAILED);
            }
            // Two references can still be a final drop when both slots die.
            int previous = releases;
            sq_newuserdata(v, 1);
            sq_setreleasehook(v, -1, release_hook);
            HSQOBJECT user;
            sq_getstackobj(v, -1, &user);
            args = &v->_stack._vals[base];
            args[2] = user;
            v->temp_reg = user;
            sq_pop(v, 1);
            CHECK(call(args, &out, cl) == SQ_JIT_NATIVE_GUARD_FAILED);
            CHECK(releases == previous && sq_type(args[2]) == OT_USERDATA);
            // The second GETK moves slot 4's old owner to the VM temporary.
            _Swap(args[2], args[4]);
            CHECK(call(args, &out, cl) == SQ_JIT_NATIVE_RETURNED);
            CHECK(releases == previous && sq_type(v->temp_reg) == OT_USERDATA);
            v->temp_reg.Null();
            CHECK(releases == previous+1);
            for(int i = 0; i < 5; ++i) args[i].Null();
            v->_top = saved_top;
            CHECK(run(v, "if(reader.pos != 1) throw \"cursor replay\""));
        }
    }
    sq_close(v);
}

static void check_both_paths(SQFunctionProto *p) {
    SQJitObservation obs = {};
    CHECK(sqjit_observe_proto(p, obs));
    CHECK(obs.direct.successes > 0);
    CHECK(obs.direct.guard_failures + obs.frame.guard_failures > 0);
}

static void test_checked_widths() {
    for(bool enabled : {false, true}) {
        SQVM *v = sq_open(128);
        auto &ctx = sqjit_context(v->_sharedstate);
        ctx.enabled = enabled;
        ctx.threshold = 1;
        if(enabled) sqjit_observe_enable(v);
        bool ok = run(v, R"(
            class Packet {
                bytes = "\xff\0AB"
                index = 0
                limit = 4
                function advance(n) {
                    if (typeof n != "integer") throw "width"
                    if (n < 0 || n > limit - index) throw "bounds"
                    index += n
                }
                function network(n) {
                    if (typeof n != "integer") throw "width"
                    if (n < 0 || n > limit - index) throw "bounds"
                    local x = 0
                    for (local i = 0; i < n; i++) x = (x << 8) | bytes[index++]
                    return x
                }
                function reversed(n) {
                    if (typeof n != "integer") throw "width"
                    if (n < 0 || n > limit - index) throw "bounds"
                    local x = 0
                    for (local i = 0; i < n; i++) x = x | (bytes[index++] << (8 * i))
                    return x
                }
                function different(n) {
                    if (typeof n != "integer\0suffix") throw "mismatch"
                    if (n < 0 || n > limit - index) throw "bounds"
                    index += n
                }
            }
            moveFn <- Packet.advance
            bigFn <- Packet.network
            littleFn <- Packet.reversed
            local p = Packet()
            for (local i = 0; i < 12; ++i) {
                p.index = 0
                p.advance(0)
                if (p.network(2) != 65280 || p.reversed(2) != 16961 || p.index != 4) throw "decode"
            }
            p.index = 1
            foreach (n in [1.5, 1.0, true, null, "1", -1, 4]) {
                foreach (method in ["advance", "network", "reversed"]) {
                    local caught = null
                    try { p[method](n) } catch (e) { caught = e }
                    if (caught != (typeof n == "integer" ? "bounds" : "width") || p.index != 1)
                        throw "invalid count"
                }
            }
            local caught = null
            try { p.different(1) } catch (e) { caught = e }
            if (caught != "mismatch" || p.index != 1) throw "type comparison"
        )");
        CHECK(ok);
        if(ok && enabled) {
            for(auto name : {"moveFn", "bigFn", "littleFn"}) {
                auto *p = _closure(named(v, name))->_function;
                auto *jit = p->_jit;
                CHECK(jit && jit->_entry && jit->_entry->_native_kind == SQ_JIT_NATIVE_BYTE_CURSOR);
                check_both_paths(p);
            }
        }
        sq_close(v);
    }
}

static void test_field_pair() {
    SQVM *v = sq_open(128);
    auto &ctx = sqjit_context(v->_sharedstate);
    ctx.enabled = true;
    ctx.threshold = 1;
    sqjit_observe_enable(v);
    bool ok = run(v, R"(
        class Span {
            high = 3
            low = 3
            function remaining() { return high - low }
            function finish() { if (high != low) throw "trailing" }
            function inverse() { if (high == low) throw "equal" }
        }
        span <- Span()
        distanceFn <- Span.remaining
        checkFn <- Span.finish
        for (local i = 0; i < 12; ++i)
            if (span.remaining() != 0 || span.finish() != null) throw "empty"
        local caught = null
        try { span.inverse() } catch (e) { caught = e }
        if (caught != "equal") throw "wrong operator"
        span.low = 5
        caught = null
        try { span.finish() } catch (e) { caught = e }
        if (caught != "trailing" || span.remaining() != -2) throw "stale fields"
        span.high = 0x7fffffffffffffff
        span.low = -1
        if (span.remaining() != (-9223372036854775807 - 1)) throw "wrap"
        span.high = 2.5
        span.low = 1
        if (span.remaining() != 1.5) throw "float"
        span.high = 1.0
        span.finish()
        span.high = 1
    )");
    CHECK(ok);
    if(ok) {
        for(auto name : {"distanceFn", "checkFn"}) {
            SQObjectPtr method = named(v, name);
            auto *cl = _closure(method);
            auto *jit = cl->_function->_jit;
            auto *native = jit ? jit->_entry : nullptr;
            CHECK(native && native->_native_kind == SQ_JIT_NATIVE_FIELD_PAIR);
            check_both_paths(cl->_function);
            if(!native || native->_native_kind != SQ_JIT_NATIVE_FIELD_PAIR) continue;
            SQObjectPtr out(SQInteger(73));
            {
                SQObjectPtr local_args[3] = {named(v, "span")};
                CHECK(!sqjit_try_execute_closure(v, cl, local_args, 1, out, 2));
            }
            SQInteger saved_top = v->_top;
            sq_reservestack(v, 32);
            SQInteger base = v->_top;
            v->_top = base + 3;
            SQObjectPtr *args = &v->_stack._vals[base];
            args[0] = named(v, "span");
            SQJitExecutionScope active(ctx, v);
            auto call = (SQJitNativeObjectFn)native->_code.Entry();
            {
                SQJitWriteLog parent(16, sq_vm_malloc, &ctx);
                CHECK(call(args, &out, cl) == SQ_JIT_NATIVE_GUARD_FAILED);
            }
            int previous = releases;
            sq_newuserdata(v, 1);
            sq_setreleasehook(v, -1, release_hook);
            HSQOBJECT user;
            sq_getstackobj(v, -1, &user);
            args = &v->_stack._vals[base];
            args[1] = user;
            v->temp_reg = user;
            sq_pop(v, 1);
            CHECK(call(args, &out, cl) == SQ_JIT_NATIVE_GUARD_FAILED);
            CHECK(releases == previous && sq_type(args[1]) == OT_USERDATA);
            CHECK(sq_type(out) == OT_INTEGER && _integer(out) == 73);
            _Swap(args[1], args[2]);
            CHECK(call(args, &out, cl) == SQ_JIT_NATIVE_RETURNED);
            CHECK(releases == previous && sq_type(v->temp_reg) == OT_USERDATA);
            v->temp_reg.Null();
            CHECK(releases == previous + 1);
            for(int i = 0; i < 3; ++i) args[i].Null();
            v->_top = saved_top;
        }
    }
    sq_close(v);
}

int main() {
    test_cursor_ownership();
    test_checked_widths();
    test_field_pair();
    for(bool enabled:{false,true}) {
        SQVM *v=sq_open(1024);
        sq_enabledebuginfo(v,SQTrue);
        SQJitContext &ctx=sqjit_context(v->_sharedstate);
        ctx.enabled=enabled;ctx.threshold=2;
        bool setup=run(v,R"(
error_count <- 0;
class Container {
    items=null;
    constructor(a){items=a}
    function first(){return items[0]}
    function _get(i){
        if(typeof i!="integer")throw null;
        if(i<0 || i>=items.len()){::error_count++;throw "bounds";}
        return items[i];
    }
    function positive(i){
        if(typeof i=="integer" && i>=0 && i<items.len())return items[i];
        throw "bounds";
    }
    function nonzero(i){if(i<1 || i>=items.len())throw "nonzero";return items[i]}
    function effect(i){::error_count++;return items[i]}
}
box <- Container([11,22,33]);
positive <- Container.positive; first <- Container.first;
nonzero <- Container.nonzero; effect <- Container.effect;
for(local n=0;n<20;n++) {
    if(box[1]!=22 || box.positive(2)!=33 || box.first()!=11)throw "read";
    if(box.nonzero(1)!=22 || box.effect(0)!=11)throw "other";
}
error_count=0;
foreach(i in [-1,3,9223372036854775807]) {
    local failed=false;try{local x=box[i];}catch(e){failed=e=="bounds";}
    if(!failed)throw "lost bounds error";
}
if(error_count!=3)throw "error path replayed or skipped";
foreach(i in [null,1.5,"missing"]) {
    local failed=false;try{local x=box[i];}catch(e){failed=true;}
    if(!failed)throw "lost type error";
}
local failed=false;try{box.nonzero(0);}catch(e){failed=e=="nonzero";}
if(!failed)throw "extra guard skipped";
box.items[1]=44;if(box[1]!=44)throw "cached element";
box.items=[55,66];if(box[1]!=66 || box.first()!=55)throw "cached field";
box.items=[];failed=false;try{local x=box[0];}catch(e){failed=e=="bounds";}
if(!failed)throw "empty array";
local shared={value=7};box.items=[shared];if(box[0]!=shared)throw "managed identity";
class Custom {
    calls=0;
    function len(){calls++;return 2}
    function _get(i){calls++;return 70+i}
}
local custom=Custom();box.items=custom;
if(box[1]!=71 || custom.calls!=2)throw "callbacks skipped or replayed";
box.items=[11,22,33];
)" );
        CHECK(setup);
        if(!setup) {sq_close(v);continue;}
        if(enabled) {
            SQObjectPtr getter=_class(named(v,"Container"))->_metamethods[MT_GET];
            SQObjectPtr positive=named(v,"positive"),first=named(v,"first");
            auto p=_closure(getter)->_function;
            CHECK(p->_jit && p->_jit->_entry && p->_jit->_entry->_native_kind==SQ_JIT_NATIVE_FIELD_ARRAY_CHECKED_ACCESSOR);
            auto q=_closure(positive)->_function,r=_closure(first)->_function;
            CHECK(q->_jit && q->_jit->_entry && q->_jit->_entry->_native_kind==SQ_JIT_NATIVE_FIELD_ARRAY_CHECKED_ACCESSOR);
            CHECK(r->_jit && r->_jit->_entry && r->_jit->_entry->_native_kind==SQ_JIT_NATIVE_FIELD_ARRAY_CONST_ACCESSOR);
            for(const char *name:{"nonzero","effect"}) {
                auto q=_closure(named(v,name))->_function;
                CHECK(!q->_jit || !q->_jit->_entry || q->_jit->_entry->_native_kind!=SQ_JIT_NATIVE_FIELD_ARRAY_CHECKED_ACCESSOR);
            }
            if(p->_jit && p->_jit->_entry) {
                auto entry=(SQJitNativeObjectFn)p->_jit->_entry->_code.Entry();
                SQObjectPtr args[]={named(v,"box"),SQObjectPtr(SQInteger(1))},out;
                SQJitExecutionScope scope(ctx,v);
                CHECK(entry(args,&out,_closure(getter))==SQ_JIT_NATIVE_RETURNED && _integer(out)==22);
                // A changed builtin must preserve the original length call.
                SQObjectPtr original=v->_sharedstate->_array_len_closure;
                sq_newclosure(v,short_length,0);HSQOBJECT replacement;sq_getstackobj(v,-1,&replacement);
                v->_sharedstate->_array_len_closure=replacement;sq_pop(v,1);
                CHECK(entry(args,&out,_closure(getter))==SQ_JIT_NATIVE_GUARD_FAILED);
                CHECK(run(v,"local caught=false;try{local x=box[1];}catch(e){caught=e==\"bounds\";}if(!caught)throw \"length override\";"));
                v->_sharedstate->_array_len_closure=original;
                // Do not suppress an observable drop of the VM scratch value.
                for(const SQObjectPtr &callable:{getter,first}) {
                    auto method=(SQJitNativeObjectFn)_closure(callable)->_function->_jit->_entry->_code.Entry();
                    int previous=releases;
                    sq_newuserdata(v,1);sq_setreleasehook(v,-1,release_hook);HSQOBJECT witness;sq_getstackobj(v,-1,&witness);
                    v->temp_reg=witness;sq_pop(v,1);
                    CHECK(method(args,&out,_closure(callable))==SQ_JIT_NATIVE_GUARD_FAILED && releases==previous);
                    v->temp_reg.Null();CHECK(releases==previous+1);
                }
            }
        }
        sq_close(v);
    }
    test_specialize_regressions();
    if(!failures)std::puts("checked accessor JIT tests passed");
    return failures?1:0;
}
