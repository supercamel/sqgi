#include "sqpcheader.h"
#include "sqvm.h"
#include "sqstdmath.h"
#include "sqstdstring.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "jit/sqjit_context.h"
#include "jit/sqjit_observe.h"
#include "jit/sqjit_platform.h"
#include <stdio.h>

static bool run(SQVM *v, const SQChar *source)
{
    SQInteger top=sq_gettop(v);
    bool ok=SQ_SUCCEEDED(sq_compilebuffer(v,source,scstrlen(source),_SC("jit-objects"),SQTrue));
    if(ok) { sq_pushroottable(v); ok=SQ_SUCCEEDED(sq_call(v,1,SQFalse,SQTrue)); }
    if(!ok) { sq_getlasterror(v); const SQChar *error=NULL; if(SQ_SUCCEEDED(sq_getstring(v,-1,&error))) scprintf(_SC("FAIL: %s\n"),error); }
    sq_settop(v,top); return ok;
}
static SQJitObservation observe(SQVM *v, const SQChar *name)
{
    SQJitObservation o={}; SQInteger top=sq_gettop(v);
    sq_pushroottable(v); sq_pushstring(v,name,-1);
    if(SQ_SUCCEEDED(sq_get(v,-2))) { HSQOBJECT value; sq_getstackobj(v,-1,&value); sqjit_observe_proto(_closure(value)->_function,o); }
    sq_settop(v,top); return o;
}
static SQJitObservation observe_method(SQVM *v, const SQChar *cls, const SQChar *method)
{
    SQJitObservation o={}; SQInteger top=sq_gettop(v);
    sq_pushroottable(v); sq_pushstring(v,cls,-1);
    if(SQ_SUCCEEDED(sq_get(v,-2))) {
        sq_pushstring(v,method,-1);
        if(SQ_SUCCEEDED(sq_rawget(v,-2))) {
            HSQOBJECT value; sq_getstackobj(v,-1,&value);
            if(sq_type(value)==OT_CLOSURE) sqjit_observe_proto(_closure(value)->_function,o);
        }
    }
    sq_settop(v,top); return o;
}
static SQInteger fake_length(HSQUIRRELVM v) { sq_pushinteger(v,9); return 1; }
static SQInteger fake_join(HSQUIRRELVM v) { sq_pushstring(v,_SC("changed"),-1); return 1; }
int main()
{
    int failures=0;
#define CHECK(c,m) do { if(!(c)) { puts("FAIL: " m); ++failures; } } while(0)
    for(int enabled=0; enabled<2; ++enabled) {
        SQVM *v=sq_open(64); SQJitContext &ctx=sqjit_context(v->_sharedstate);
        ctx.enabled=enabled!=0; ctx.threshold=1; sqjit_observe_enable(v);
        CHECK(run(v,_SC(R"SQ(
            function item(owner) { return owner.items[2] }
            function negative_item(owner) { return owner.items[-1] }
            function indexed_get(key) { return items[2] }
            function numeric_get(key) { return key*2+1 }
            class NumericProxy { _get=::numeric_get; }
            local numeric=NumericProxy();
            for(local i=0;i<5;i++) {
                if(numeric[4]!=9 || numeric[1.5]!=4.0) throw "numeric metamethod";
            }
            local invalid=false;
            try { numeric["bad"] } catch(e) { invalid=true }
            if(!invalid) throw "numeric metamethod type fallback";
            class Indexed {
                items=null;
                constructor() { items=[10,20,30] }
                _get=::indexed_get;
            }
            local obj=Indexed();
            for(local i=0;i<5;i++) {
                if(item(obj)!=30 || obj[99]!=30) throw "constant accessor";
                obj.items[2]=40;
                if(item(obj)!=40 || obj[99]!=40) throw "updated element";
                obj.items=[10,20,30];
            }
            local kept=[7]; obj.items[2]=kept.weakref();
            if(item(obj)!=kept || obj[99]!=kept) throw "weak element";
            obj.items=[1];
            local errors=0;
            try { item(obj) } catch(e) { errors++ }
            try { obj[99] } catch(e) { errors++ }
            if(errors!=2) throw "short array fallback";
            obj.items={[2]=51,[-1]=72};
            if(item(obj)!=51 || obj[99]!=51 || negative_item(obj)!=72)
                throw "non-array fallback";
            local effects=0;
            local delegated={}; delegated.setdelegate({
                _get=function(key) { effects++; return [0,0,61] }
            });
            if(item(delegated)!=61 || effects!=1) throw "field lookup fallback";
            local calls=0;
            setdebughook(function(...) { calls++ });
            obj.items=[0,0,13];
            if(obj[99]!=13 || item(obj)!=13) throw "debug accessor";
            setdebughook(null);
            if(calls==0) throw "debug hook skipped";
            // A bound environment must still replace the supplied receiver.
            local environment={items=[0,0,83]};
            local bound=indexed_get.bindenv(environment);
            if(bound.call(obj,0)!=83) throw "bound environment";
        )SQ")),"constant-index accessors and metamethod fallback");
        if(enabled) {
            SQJitObservation getter=observe(v,_SC("item"));
            CHECK(getter.compilation.compiled && getter.compilation.backend==SQ_JIT_BACKEND_CPP,
                "integer literal accessor uses the portable specialization");
            CHECK(getter.direct.successes>0,"constant accessor executes directly");
            CHECK(observe(v,_SC("indexed_get")).direct.successes>0,
                "metamethod calls reuse compiled entries without a VM frame");
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE || defined(SQJIT_BACKEND_LLVM)
            CHECK(observe(v,_SC("numeric_get")).direct.successes>0,
                "metamethod calls execute generated scalar code directly");
#endif
        }
        CHECK(run(v,_SC(
            "function marker(x) { return typeof x }\n"
            "function transfer(t,a,n) { marker(0); local sum=0; for(local i=0;i<n;i++) { local previous=t.active; t.active=t.spare; t.spare=previous; t.label=i%2==0?\"even\":\"odd\"; sum+=t.active[0]+t.label.len()+a[i]*2 }; return sum }\n"
            "function numeric(t,n) { local sum=0; for(local i=0;i<n;i++) { t.value=t.value+1; sum+=t.value }; return sum }\n"
            "class Fields { active=null; spare=null; label=\"init\"; value=0; constructor(){ active=[1];spare=[2] } }\n"
            "for(local j=0;j<3;j++) { foreach(t in [{active=[1],spare=[2],label=\"init\"},Fields()]) {\n"
            " local a=t.active.weakref(), b=t.spare.weakref(); if(transfer(t,[10,20,30,40],4)!=220 || t.active!=a.ref() || t.spare!=b.ref() || t.label!=\"odd\") throw \"object transfers\";\n"
            " if(transfer(t,[1,1,1,1],0)!=0 || t.active!=a.ref()) throw \"zero trip\";\n"
            "}\n"
            "local f=Fields(); if(numeric(f,20)!=210 || f.value!=20) throw \"instance scalar fields\"; }\n"
            "local t={active=[1],spare=[2],label=\"init\"}; local a=t.active.weakref(), b=t.spare.weakref();\n"
            "local caught=false;try { transfer(t,[10,20,\"bad\",40],4) } catch(e) {caught=true};\n"
            "if(!caught || t.active!=b.ref() || t.spare!=a.ref() || t.label!=\"even\") throw \"late guard partial replay\";\n"
            "t={active=[1],spare=[2],label=\"init\"}; t.spare=t.active; if(transfer(t,[1,1,1,1],4)!=26 || t.active!=t.spare) throw \"aliased owners\";\n"
        )),"object values, aliases, tags and rollback");
        CHECK(run(v,_SC(
            "class ArrayVector { values=null; constructor(x,y,z){values=[x,y,z]} }\n"
            "function array_dot(a,b) { return a.values[0]*b.values[0]+a.values[1]*b.values[1]+a.values[2]*b.values[2] }\n"
            "function array_update(a,b) { a.values[0]=a.values[0]+b.values[0]; a.values[1]=a.values[1]+b.values[1]; a.values[2]=a.values[2]+b.values[2]; return a.values[2] }\n"
            "function nested_read(a) { local row=a.values[1]; return row[0]+row[1] }\n"
            "function array_zero(a) { a.values[0]=0.25 }\n"
            "function borrowed_after_write(a) {local old=a.values;a.values=0;return old[0]+old[1]}\n"
            "for(local j=0;j<3;j++) { local a=ArrayVector(1.25,2.5,3.75),b=ArrayVector(4.25,5.5,6.75);\n"
            " if(array_dot(a,b)!=44.375) throw \"array member dot\";\n"
            " if(array_update(a,b)!=10.5 || a.values[0]!=5.5 || a.values[1]!=8.0) throw \"array member update\";\n"
            " if(array_zero(a)!=null || a.values[0]!=0.25) throw \"implicit null mutation return\";\n"
            " local owner=ArrayVector(1.25,2.5,3.75);if(borrowed_after_write(owner)!=3.75 || owner.values!=0) throw \"displaced array owner\";\n"
            " if(nested_read({values=[[9],[1.25,2.5]]})!=3.75) throw \"nested borrowed array\"; }\n"
            "local a=ArrayVector(1.25,2.5,3.75),b=ArrayVector(4.25,5.5,6.75);\n"
            "b.values=[4.25,null,6.75]; local caught=false; try{array_update(a,b)}catch(e){caught=true};\n"
            "if(!caught || a.values[0]!=5.5 || a.values[1]!=2.5 || a.values[2]!=3.75) throw \"array update fallback replay\";\n"
            "b.values=[4.25]; caught=false;try{array_dot(a,b)}catch(e){caught=true};if(!caught) throw \"short member array\";\n"
            "a=ArrayVector(1.25,2.5,3.75);if(array_update(a,a)!=7.5 || a.values[0]!=2.5 || a.values[1]!=5.0) throw \"aliased member arrays\";\n"
            "local owner={values=[1.25,null]};caught=false;try{borrowed_after_write(owner)}catch(e){caught=true};if(!caught || owner.values!=0) throw \"displaced owner fallback\";\n"
        )),"native array-backed methods and fallback");
        CHECK(run(v,_SC(
            "class MethodVec { x=0.0; y=0.0; values=null; constructor(x,y){this.x=x;this.y=y;this.values=[x,y]}\n"
            "  function dot(other) { return this.x*other.x+this.y*other.y }\n"
            "  function shift(dx,dy) { this.x=this.x+dx; this.y=this.y+dy; return this.x+this.y }\n"
            "  function bump(d) { this.values[0]=this.values[0]+d; this.values[1]=this.values[1]+d; return this.values[0]+this.values[1] }\n"
            "}\n"
            "for(local j=0;j<5;j++) { local a=MethodVec(1.5,2.5),b=MethodVec(2.0,4.0);\n"
            "  if(a.dot(b)!=13.0) throw \"method dot\";\n"
            "  if(a.shift(0.5,-1.5)!=3.0 || a.x!=2.0 || a.y!=1.0) throw \"method shift\";\n"
            "  if(a.bump(1.0)!=6.0 || a.values[1]!=3.5) throw \"method bump\"; }\n"
            "local t={x=3.0,y=4.0}; if(MethodVec.dot.call(t,t)!=25.0) throw \"method polymorphic call\";\n"
        )),"class methods execute and guard cleanly");
#if SQJIT_HAS_X64_NATIVE
        if(enabled) {
            CHECK(observe(v,_SC("array_dot")).frame.successes>0 && observe(v,_SC("array_dot")).direct.successes>0,"array member dot executes natively");
            CHECK(observe(v,_SC("array_update")).frame.successes>0 && observe(v,_SC("array_update")).direct.successes>0,"array member mutation executes natively");
            CHECK(observe(v,_SC("array_update")).direct.guard_failures>0,"member mutation guard triggers rollback");
            CHECK(observe(v,_SC("nested_read")).direct.successes>0,"nested array reads execute natively");
            CHECK(observe(v,_SC("array_zero")).direct.successes>0,"implicit null mutator executes natively");
            CHECK(observe(v,_SC("borrowed_after_write")).direct.successes>0 && observe(v,_SC("borrowed_after_write")).direct.guard_failures>0,
                "displaced array owners survive native reads and guard rollback");
            CHECK(observe(v,_SC("transfer")).loop.successes>0,"object transfers execute natively");
            CHECK(observe(v,_SC("transfer")).loop.guard_failures>0,"late guard actually uses native rollback");
            CHECK(observe(v,_SC("numeric")).frame.successes>0,"instance field arithmetic executes natively");
            CHECK(observe_method(v,_SC("MethodVec"),_SC("dot")).direct.successes>0,"class method dot executes natively");
            CHECK(observe_method(v,_SC("MethodVec"),_SC("shift")).direct.successes>0,"class method field mutation executes natively");
            CHECK(observe_method(v,_SC("MethodVec"),_SC("bump")).direct.successes>0,"class method array mutation executes natively");
        }
#endif
        CHECK(run(v, _SC(R"SQ(
            class ByteBuffer {
                data="a\0b"
                pos=1
                function remaining() { return data.len()-pos }
            }
            function available(s,n) { return s.len()-n }
            function nonempty(s) {
                if (typeof s!="string" || !s.len()) return false
                foreach (c in s) if (c == 0) return false
                return true
            }
            local buf=ByteBuffer()
            for(local i=0;i<4;++i) {
                if(!nonempty("abc") || nonempty("")) throw "empty string"
                if(buf.remaining()!=2 || available(buf.data,0)!=3) throw "embedded NUL"
            }
            buf.data=""; buf.pos=2
            if(buf.remaining()!=-2 || available("",-1)!=1) throw "changed size"
            class OtherBuffer { pos=2; padding=9; data="abcde" }
            if(ByteBuffer.remaining.call(OtherBuffer())!=3) throw "different class"
            if(ByteBuffer.remaining.call({pos=1,data="1234"})!=3) throw "table"
            buf.data=[1,2,3]
            if(buf.remaining()!=1 || available(buf.data,2)!=1) throw "array fallback"
            local count=0
            buf.data={len=function() { ++count; return 20 }}
            if(buf.remaining()!=18 || available(buf.data,3)!=17 || count!=2) throw "custom len"
            buf.data=null
            local caught=false
            try { buf.remaining() } catch(_) { caught=true }
            if(!caught) throw "null receiver"
        )SQ")), "guarded string lengths in whole functions");
#if SQJIT_HAS_X64_NATIVE
        if(enabled) {
            CHECK(observe_method(v,_SC("ByteBuffer"),_SC("remaining")).direct.successes>0,
                "method reading a string field executes natively");
            CHECK(observe(v,_SC("available")).direct.successes>0,
                "string argument length executes natively");
        }
#endif
        // A replaced default delegate must remain observable after compilation.
        sq_getdefaultdelegate(v,OT_STRING); sq_pushstring(v,_SC("len"),-1); sq_newclosure(v,fake_length,0); sq_rawset(v,-3); sq_pop(v,1);
        CHECK(run(v,_SC("local t={active=[1],spare=[2],label=\"init\"}; if(transfer(t,[1,1,1,1],4)!=50) throw \"rebound string delegate\";")),"string length identity guard");
        CHECK(run(v,_SC("if(!nonempty(\"\") || ByteBuffer().remaining()!=8 || available(\"abc\",2)!=7) throw \"changed delegate\";")),
            "method and argument use replaced string delegate");
        // Whole-function OO/class inlining: inheritance, polymorphic dispatch,
        // base.constructor/base.method, this.method, 0-field states, array(const, fill),
        // and guard invalidation on class/base/array mutation.
        CHECK(run(v,_SC(R"SQ(
            class PolyBase {
                function area() { return 0.0 }
                function scale(f) {}
            }
            class PolyCircle extends PolyBase {
                r = 0.0
                constructor(r) { this.r = r }
                function area() { return 3.0 * this.r * this.r }
                function scale(f) { this.r = this.r * f }
            }
            class PolyRect extends PolyBase {
                w = 0.0; h = 0.0
                constructor(w, h) { this.w = w; this.h = h }
                function area() { return this.w * this.h }
                function scale(f) { this.w = this.w * f; this.h = this.h * f }
            }
            function oo_poly_driver(n) {
                local shapes = [PolyCircle(2.0), PolyRect(3.0, 4.0)]
                local sum = 0.0
                for (local i = 0; i < n; i++) {
                    local s = shapes[i & 1]
                    sum = sum + s.area()
                    s.scale((i & 2) == 0 ? 2.0 : 0.5)
                }
                return sum
            }
            class CompBody {
                x = 0.0
                constructor(x) { this.x = x }
                function bump(dx) { this.x = this.x + dx; return this.x }
            }
            class CompBase {
                body = null; weight = 1.0
                constructor(x, w) { this.body = CompBody(x); this.weight = w }
                function step(dx) { return this.body.bump(dx) * this.weight }
            }
            class CompSubA extends CompBase {
                bonus = 0.0
                constructor(x, w, b) { base.constructor(x, w); this.bonus = b }
                function step(dx) { return base.step(dx + this.bonus) + 1.0 }
            }
            class CompSubB extends CompBase {
                scale_x = 1.0
                constructor(x, w, s) { base.constructor(x, w); this.scale_x = s }
                function step(dx) { return base.step(dx * this.scale_x) + 2.0 }
            }
            function oo_base_driver(n) {
                local items = [CompSubA(1.0, 2.0, 0.5), CompSubB(2.0, 3.0, 0.25)]
                local sum = 0.0
                for (local i = 0; i < n; i++) {
                    sum = sum + items[i & 1].step(1.0)
                }
                return sum
            }
            class StateBase { function handle(ctx, b) { return 0 } }
            class StateA extends StateBase {
                function handle(ctx, b) {
                    if (b == 1) { ctx.set_state(ctx.sb); return 10 }
                    return 1
                }
            }
            class StateB extends StateBase {
                function handle(ctx, b) {
                    ctx.acc = ctx.acc + b
                    ctx.set_state(ctx.sc)
                    return 20
                }
            }
            class StateC extends StateBase {
                function handle(ctx, b) {
                    ctx.acc = (ctx.acc ^ b) & 255
                    ctx.set_state(ctx.sa)
                    return 30
                }
            }
            class StateCtx {
                sa = null; sb = null; sc = null; st = null; acc = 0
                constructor() {
                    this.sa = StateA(); this.sb = StateB(); this.sc = StateC()
                    this.st = this.sa; this.acc = 0
                }
                function set_state(s) { this.st = s }
                function feed(b) { return this.st.handle(this, b) }
            }
            function oo_fsm_driver(n) {
                local seq = [0, 1, 7, 3, 1, 5, 2, 0]
                local ctx = StateCtx()
                local sum = 0
                for (local i = 0; i < n; i++) {
                    sum = sum + ctx.feed(seq[i & 7])
                }
                return sum + ctx.acc
            }
            class SmallRing {
                buf = null; cap = 0; mask = 0; head = 0; tail = 0; count = 0
                constructor(cap) {
                    this.buf = array(cap, 0)
                    this.cap = cap; this.mask = cap - 1
                    this.head = 0; this.tail = 0; this.count = 0
                }
                function is_empty() { return this.count == 0 }
                function push(v) {
                    if (this.count == this.cap) return false
                    this.buf[this.tail] = v
                    this.tail = (this.tail + 1) & this.mask
                    this.count = this.count + 1
                    return true
                }
                function pop() {
                    if (this.count == 0) return -1
                    local v = this.buf[this.head]
                    this.head = (this.head + 1) & this.mask
                    this.count = this.count - 1
                    return v
                }
            }
            function oo_ring_driver(n) {
                local q = SmallRing(8)
                local sum = 0
                for (local i = 0; i < n; i++) {
                    q.push((i * 3 + 1) & 63)
                    q.push((i * 5 + 2) & 63)
                    if (!q.is_empty()) sum = sum + q.pop()
                }
                while (!q.is_empty()) sum = sum + q.pop()
                return sum
            }
            for (local k = 0; k < 4; k++) {
                if (oo_poly_driver(8) != 240.0) throw "oo_poly_driver";
                if (oo_base_driver(6) != 55.5) throw "oo_base_driver";
                if (oo_fsm_driver(16) != 264) throw "oo_fsm_driver";
                if (oo_ring_driver(12) != 329) throw "oo_ring_driver";
            }
            // Guard invalidation: mutating derived method, base method, and global array.
            local old_area = PolyCircle.area
            PolyCircle.area <- function() { return 100.0 }
            if (oo_poly_driver(2) != 112.0) throw "oo_poly_driver mutated derived method";
            PolyCircle.area <- old_area
            local old_step = CompBase.step
            CompBase.step <- function(dx) { return 10.0 }
            if (oo_base_driver(2) != 23.0) throw "oo_base_driver mutated base method";
            CompBase.step <- old_step
            local old_array = array
            local array_calls = 0
            array <- function(n, fill = null) { array_calls++; return old_array(n, fill) }
            oo_ring_driver(1)
            array <- old_array
            if (array_calls != 1) throw "oo_ring_driver mutated array";
        )SQ")),"whole-function OO class inlining and guard invalidation");
#ifdef SQJIT_BACKEND_LLVM
        if(enabled) {
            CHECK(observe(v,_SC("oo_poly_driver")).compilation.compiled &&
                  observe(v,_SC("oo_poly_driver")).compilation.backend==SQ_JIT_BACKEND_LLVM &&
                  observe(v,_SC("oo_poly_driver")).frame.successes>0,
                  "oo_poly_driver compiles and runs natively via LLVM");
            CHECK(observe(v,_SC("oo_base_driver")).compilation.compiled &&
                  observe(v,_SC("oo_base_driver")).compilation.backend==SQ_JIT_BACKEND_LLVM &&
                  observe(v,_SC("oo_base_driver")).frame.successes>0,
                  "oo_base_driver compiles and runs natively via LLVM");
            CHECK(observe(v,_SC("oo_fsm_driver")).compilation.compiled &&
                  observe(v,_SC("oo_fsm_driver")).compilation.backend==SQ_JIT_BACKEND_LLVM &&
                  observe(v,_SC("oo_fsm_driver")).frame.successes>0,
                  "oo_fsm_driver compiles and runs natively via LLVM");
            CHECK(observe(v,_SC("oo_ring_driver")).compilation.compiled &&
                  observe(v,_SC("oo_ring_driver")).compilation.backend==SQ_JIT_BACKEND_LLVM &&
                  observe(v,_SC("oo_ring_driver")).frame.successes>0,
                  "oo_ring_driver compiles and runs natively via LLVM");
        }
#endif
        sq_close(v);

        // Comprehensive tests for Wave 1A/1B/2A/2B/3 JIT passes + guard invalidation.
        SQVM *v2=sq_open(1024); SQJitContext &ctx2=sqjit_context(v2->_sharedstate);
        ctx2.enabled=enabled!=0; ctx2.threshold=1; sqjit_observe_enable(v2);
        CHECK(run(v2,_SC(R"SQ(
            function caught(n) { try { if(n) throw n; return 1 } catch(e) { return e+1 } }
            function nested(n) {
                try { try { throw n } catch(e) { throw e+10 } } catch(e) { return e*2 }
            }
            function caught_flag() { try { throw false } catch(e) { return 17 } }
            function caught_number() { try { throw 3.5 } catch(e) { return 19 } }
            if(caught(41)!=42 || caught(0)!=1) throw "caught return"
        )SQ")),"caught scalar returned and no-throw path");
        sq_getlasterror(v2);
        SQInteger last=0;
        CHECK(SQ_SUCCEEDED(sq_getinteger(v2,-1,&last)) && last==41,"sq_getlasterror survives a native catch and no-throw call");
        sq_pop(v2,1);
        CHECK(run(v2,_SC("if(nested(5)!=30) throw 1;")) && sq_type(v2->_lasterror)==OT_INTEGER &&
            _integer(v2->_lasterror)==15,"nested handlers publish only the last throw");
        CHECK(run(v2,_SC("if(caught_flag()!=17) throw 2;")) && sq_type(v2->_lasterror)==OT_BOOL &&
            !_integer(v2->_lasterror),"dead catch variable still updates the boolean error");
        CHECK(run(v2,_SC("if(caught_number()!=19) throw 3;")) && sq_type(v2->_lasterror)==OT_FLOAT &&
            _float(v2->_lasterror)==3.5,"dead catch variable preserves a floating point error");
#ifdef SQJIT_BACKEND_LLVM
        if(enabled) for(const char *name:{"caught","nested","caught_flag","caught_number"})
            CHECK(observe(v2,name).frame.successes>0,"caught scalar must be tested on LLVM machine code");
#endif
        CHECK(run(v2,_SC(R"SQ(
            // 1. Default parameters & varargs inlining + rebinding guard.
            function def_add(a, b = 10, c = 5) { return a + b * 2 + c }
            function var_sum(b0, ...) {
                local s = b0
                for (local i = 0; i < vargv.len(); i++) s = s + vargv[i]
                return s
            }
            function test_def_var(n) {
                local s = 0
                for (local i = 0; i < n; i++) {
                    s = s + def_add(i) + def_add(i, 3) + var_sum(1, i, i + 2)
                }
                return s
            }
            for (local k = 0; k < 4; k++) if (test_def_var(6) != 294) throw "test_def_var";
            local old_def_add = def_add
            def_add <- function(a, b = 10, c = 5) { return 1 }
            if (test_def_var(2) != 12) throw "test_def_var guard";
            def_add <- old_def_add

            // 2. Static try/catch/throw lowering + live catch var.
            function test_try_catch(n) {
                local s = 0
                for (local i = 0; i < n; i++) {
                    try {
                        if ((i & 3) == 3) throw i * 7
                        s = s + i
                    } catch(e) {
                        s = s + e
                    }
                }
                return s
            }
            for (local k = 0; k < 4; k++) if (test_try_catch(8) != 88) throw "test_try_catch";

            // 3. Mutual recursion (cursor), void int-array recursion, foreach, str->str/arr tables, 2D jagged array.
            function rec_b(s, st) {
                local pos = st[0]
                if (pos >= s.len()) return 0
                local ch = s[pos]
                st[0] = pos + 1
                return ch - 48
            }
            function rec_a(s, st) {
                local acc = rec_b(s, st)
                if (st[0] < s.len() && s[st[0]] == 43) {
                    st[0] = st[0] + 1
                    acc = acc + rec_a(s, st)
                }
                return acc
            }
            function test_mutual_rec(n) {
                local expr = "1+2+3+4"
                local total = 0
                for (local i = 0; i < n; i++) {
                    local st = [0]
                    total = total + rec_a(expr, st)
                }
                return total
            }
            function swap_rev(a, lo, hi) {
                if (lo >= hi) return
                local t = a[lo]; a[lo] = a[hi]; a[hi] = t
                swap_rev(a, lo + 1, hi - 1)
            }
            function test_void_rec_arr(n) {
                local a = [1, 2, 3, 4, 5]
                for (local i = 0; i < n; i++) swap_rev(a, 0, 4)
                return a[0] * 10 + a[4]
            }
            function test_foreach_tables_2d(n) {
                local arr = [2, 4, 6]
                local smap = { a = "xy", b = "z" }
                local imap = { a = 3, b = 7 }
                local amap = { k = [10, 20] }
                local grid = array(2, null)
                grid[0] = [1, 2]; grid[1] = [3, 4]
                local total = 0
                for (local i = 0; i < n; i++) {
                    foreach (v in arr) total = total + v
                    foreach (k, v in imap) total = total + v + smap[k].len()
                    total = total + amap["k"][i & 1] + grid[i & 1][(i >> 1) & 1]
                }
                return total
            }
            for (local k = 0; k < 4; k++) {
                if (test_mutual_rec(5) != 50) throw "test_mutual_rec";
                if (test_void_rec_arr(3) != 51) throw "test_void_rec_arr";
                if (test_foreach_tables_2d(4) != 170) throw "test_foreach_tables_2d";
            }

            // 4. Class _get/_set metamethod inlining + local table setdelegate + guard invalidation.
            class ProxyBox {
                _a = 0
                function _get(k) {
                    if (k == "v") return this._a
                    throw null
                }
                function _set(k, val) {
                    if (k == "v") { this._a = val; return val }
                    throw null
                }
            }
            function test_proxy_delegate(n) {
                local p = ProxyBox()
                local d = { bias = 5 }
                local t = { x = 1 }
                t.setdelegate(d)
                local s = 0
                for (local i = 0; i < n; i++) {
                    p.v = p.v + i + t.bias + t.x
                    s = s + p.v
                }
                return s
            }
            for (local k = 0; k < 4; k++) if (test_proxy_delegate(4) != 70) throw "test_proxy_delegate";
            local old_box = ProxyBox
            class ProxyBoxAlt {
                _a = 0
                function _get(k) { return 100 }
                function _set(k, val) { this._a = val; return val }
            }
            ProxyBox <- ProxyBoxAlt
            if (test_proxy_delegate(1) != 100) throw "test_proxy_delegate class guard";
            ProxyBox <- old_box

            // 5. Generator foreach fusion + rebinding guard.
            function gen_seq(m) {
                for (local i = 0; i < m; i++) yield i * 3 + 1
            }
            function test_gen_stream(n) {
                local s = 0
                for (local i = 0; i < n; i++) {
                    foreach (v in gen_seq(5)) s = s + v
                }
                return s
            }
            for (local k = 0; k < 4; k++) if (test_gen_stream(3) != 105) throw "test_gen_stream";
            local old_gen = gen_seq
            gen_seq <- function(m) { yield 42 }
            if (test_gen_stream(2) != 84) throw "test_gen_stream guard";
            gen_seq <- old_gen

            // 6. Array filter/map/reduce with local closures.
            function test_array_ho(n) {
                local arr0 = [1, 2, 3, 4, 5, 6]
                local s = 0
                for (local i = 0; i < n; i++) {
                    local evens = arr0.filter(function(idx, v) { return (v & 1) == 0 })
                    local doubled = evens.map(function(v) { return v * 2 })
                    s = s + doubled.reduce(function(a, b) { return a + b })
                }
                return s
            }
            for (local k = 0; k < 4; k++) if (test_array_ho(3) != 72) throw "test_array_ho";

            // 7. Closure factory + mutable _OP_SETOUTER + closure array + factory rebinding guard.
            function make_ctr(start, step) {
                local c = start
                return function(add) {
                    c = c + step + add
                    return c
                }
            }
            function test_closures(n) {
                local c1 = make_ctr(1, 2)
                local c2 = make_ctr(10, 3)
                local arr = [c1, c2]
                local s = 0
                for (local i = 0; i < n; i++) {
                    s = s + arr[i & 1](i)
                }
                return s
            }
            for (local k = 0; k < 4; k++) if (test_closures(4) != 44) throw "test_closures";
            local old_ctr = make_ctr
            make_ctr <- function(start, step) { return function(add) { return 1 } }
            if (test_closures(4) != 4) throw "test_closures guard";
            make_ctr <- old_ctr

            // 8. Wave 3 Arena OO: dynamic BST, polymorphic AST, tree with children array, LRU int->obj table, object array sort.
            class TNode {
                k = 0; v = 0; l = null; r = null
                constructor(k, v) { this.k = k; this.v = v; this.l = null; this.r = null }
                function ins(k, v) {
                    if (k < this.k) { if (this.l == null) this.l = TNode(k, v); else this.l.ins(k, v) }
                    else if (k > this.k) { if (this.r == null) this.r = TNode(k, v); else this.r.ins(k, v) }
                    else this.v = v
                }
                function get(k) {
                    local cur = this
                    while (cur != null) {
                        if (k == cur.k) return cur.v
                        cur = k < cur.k ? cur.l : cur.r
                    }
                    return -1
                }
            }
            function test_arena_bst(n) {
                local root = TNode(5, 50)
                for (local i = 0; i < 10; i++) root.ins((i * 3 + 1) % 11, i + 1)
                local s = 0
                for (local i = 0; i < n; i++) s = s + root.get(i % 11)
                return s
            }
            class TAst { function eval(x) { return 0 } }
            class TConst extends TAst { v = 0; constructor(v) { this.v = v } function eval(x) { return this.v } }
            class TAdd extends TAst { l = null; r = null; constructor(l, r) { this.l = l; this.r = r } function eval(x) { return this.l.eval(x) + this.r.eval(x) } }
            class TMul extends TAst { l = null; r = null; constructor(l, r) { this.l = l; this.r = r } function eval(x) { return this.l.eval(x) * this.r.eval(x) + x } }
            function test_arena_ast(n) {
                local arr = []
                for (local k = 0; k < 4; k++) arr.append(TConst(k + 2))
                arr.append(TAdd(arr[0], arr[1]))
                arr.append(TMul(arr[4], arr[2]))
                local root = arr[arr.len() - 1]
                local s = 0
                for (local i = 0; i < n; i++) s = s + root.eval(i)
                return s
            }
            class TScene {
                w = 0.0; children = null
                constructor(w) { this.w = w; this.children = [] }
                function add(c) { this.children.append(c); return c }
                function total(scale) {
                    local s = this.w * scale
                    for (local i = 0; i < this.children.len(); i++) s = s + this.children[i].total(scale * 0.5)
                    return s
                }
            }
            function test_arena_truth(x) {
                local r = TScene(x)
                r.add(TScene(1.0))
                local value = r.w || 0.5
                return (r.w ? 1 : 0) + (value == 0.5 ? 10 : 0)
            }
            function test_arena_scene(n) {
                local r = TScene(2.0)
                for (local i = 0; i < 3; i++) r.add(TScene((i + 1).tofloat()))
                local s = 0.0
                for (local i = 0; i < n; i++) s = s + r.total(1.0)
                return s
            }
            class TEntry { key = 0; val = 0; prev = null; next = null; constructor(k, v) { this.key = k; this.val = v } }
            class TMap {
                m = null; head = null
                constructor() { this.m = {}; this.head = null }
                function set(k, v) {
                    if (k in this.m) { this.m[k].val = v; return }
                    local e = TEntry(k, v)
                    e.next = this.head; this.head = e
                    this.m[k] <- e
                }
                function del(k) {
                    if (k in this.m) delete this.m[k]
                }
                function get(k) { return (k in this.m) ? this.m[k].val : -1 }
            }
            function test_arena_table(n) {
                local tm = TMap()
                local s = 0
                for (local i = 0; i < n; i++) {
                    tm.set(i & 7, i * 3)
                    s = s + tm.get(i & 7)
                    if ((i & 3) == 3) tm.del((i - 2) & 7)
                    s = s + tm.get((i - 2) & 7)
                }
                return s
            }
            class TItem { id = 0; score = 0; constructor(id, sc) { this.id = id; this.score = sc } }
            function t_cmp(a, b) {
                if (a.score != b.score) return a.score < b.score ? -1 : 1
                return a.id < b.id ? -1 : (a.id > b.id ? 1 : 0)
            }
            function test_arena_sort(n) {
                local items = []
                for (local i = 0; i < 6; i++) items.append(TItem(i, (i * 5 + 3) % 7))
                local s = 0
                for (local i = 0; i < n; i++) {
                    items[i % 6].score = (items[i % 6].score + i + 1) % 13
                    items.sort(t_cmp)
                    s = s + items[0].score * 10 + items[5].id
                }
                return s
            }
            for (local k = 0; k < 4; k++) {
                if (test_arena_bst(11) != 54) throw "test_arena_bst";
                if (test_arena_ast(5) != 110) throw "test_arena_ast";
                if (test_arena_truth(1.0) != 1 || test_arena_truth(-0.0) != 10 ||
                    test_arena_truth(0.0 / 0.0) != 1) throw "arena float truth";
                if (test_arena_scene(4) != 20.0) throw "test_arena_scene";
                if (test_arena_table(10) != 197) throw "test_arena_table";
                if (test_arena_sort(6) != 14) throw "test_arena_sort";
            }
            // Arena guard invalidation: class method mutation + comparator rebinding.
            local old_eval = TConst.eval
            TConst.eval <- function(x) { return 1 }
            if (test_arena_ast(2) != 5) throw "test_arena_ast method guard";
            TConst.eval <- old_eval
            local old_cmp = t_cmp
            t_cmp <- function(a, b) { return a.score > b.score ? -1 : (a.score < b.score ? 1 : 0) }
            local desc_res = test_arena_sort(2)
            t_cmp <- old_cmp
            if (desc_res == test_arena_sort(2)) throw "test_arena_sort cmp guard";
        )SQ")),"Wave 1-3 JIT passes and guard invalidation");
        CHECK(run(v2,_SC(R"SQ(
            // Cross all three inline capacities. Early references must survive
            // relocation, and array length and table membership must be exact.
            function test_arena_growth(n) {
                local nodes = []
                local by_id = {}
                for (local i = 0; i < n; ++i) {
                    local node = TScene(i.tofloat())
                    nodes.append(node)
                    by_id[i] <- node
                    if (i != 0) nodes[0].add(node)
                }
                for (local i = 0; i < n; ++i) {
                    by_id[i] = nodes[n-1-i]
                    if (i % 2 == 0) delete by_id[i]
                }
                local sum = nodes[0].total(2.0)
                for (local i = 0; i < n; ++i) if (i in by_id) sum = sum + by_id[i].w
                return sum
            }
            class TChain {
                next = null
                constructor(prev) { this.next = prev }
                function count() { return this.next == null ? 1 : this.next.count()+1 }
            }
            function test_arena_depth(n) {
                local chain = TChain(null)
                for (local i = 1; i < n; ++i) chain = TChain(chain)
                return chain.count()
            }
            function test_arena_cast(x) {
                local items = []
                items.append(TScene(x))
                return items[0].w.tointeger()
            }
            function read_score(obj) { return obj.val }
            read_alias <- read_score
            function test_arena_alias(n) {
                local items = []
                for (local i = 0; i < n; ++i) items.append(TEntry(i, i+1))
                return read_score(items[0]) + read_alias(items[n-1])
            }
            TAlias <- TEntry
            function test_arena_classes(n) {
                local items = []
                for (local i = 0; i < n; ++i) items.append(TEntry(i, i+1))
                items.append(TAlias(3, 7))
                return items[0].val + items[n].val
            }
            for (local k = 0; k < 4; ++k) {
                if (test_arena_growth(900) != 606600.0) throw "arena growth"
                if (test_arena_depth(7) != 7) throw "recursive arena"
                if (test_arena_cast(-3.75) != -3 || test_arena_cast(9.25) != 9) throw "arena conversion"
                if (test_arena_alias(10) != 11 || test_arena_classes(5) != 8) throw "arena aliases"
            }
            if (test_arena_depth(90) != 90) throw "depth replay"
            read_alias <- function(o) { return 41 }
            if (test_arena_alias(10) != 42) throw "second function key not guarded"
            class TOtherEntry { val = 90; constructor(k,v) {} }
            TAlias <- TOtherEntry
            if (test_arena_classes(5) != 91) throw "second class key not guarded"
        )SQ")), "arena relocation, recursion limits and independent root bindings");
        CHECK(run(v2,_SC(R"SQ(
            function test_seq_walk(n) {
                local data = {a = 1, ba = 2, bba = 3, bbba = 4, aa = 5}
                local keys = ["a","ba","bba","bbba","aa"]
                local total = 0
                for (local i = 0; i < n; ++i) {
                    foreach (k, v in data) {
                        total = (total*31 + k.len()*17 + v) & 65535
                        local q = keys[i % 5]
                        data[q] = data[q]+1
                    }
                }
                return total
            }
            function test_seq_shape(change) {
                local data = {a = 1, aa = 2}
                local alias = data
                local total = 0
                foreach (k, v in alias) total += v
                if (change) {
                    delete alias["a"]
                    alias["aaa"] <- 8
                }
                foreach (k, v in data) total += k.len()*v
                return total
            }
            // The reference walks a real VM table, including colliding keys.
            local reference = {a = 1, ba = 2, bba = 3, bbba = 4, aa = 5}
            local expected = 0
            for (local i = 0; i < 8; ++i) {
                foreach (k, v in reference) {
                    expected = (expected*31 + k.len()*17 + v) & 65535
                    local q = ["a","ba","bba","bbba","aa"][i % 5]
                    reference[q]++
                }
            }
            for (local j = 0; j < 5; ++j) {
                if (test_seq_walk(8) != expected || test_seq_walk(0) != 0) throw "table traversal order"
                if (test_seq_shape(0) != 8 || test_seq_shape(1) != 31) throw "table shape changed through alias"
            }
        )SQ")), "foreach preserves VM key order and observes value updates");
#if SQJIT_HAS_X64_NATIVE
        sq_pushroottable(v2); sqstd_register_mathlib(v2); sq_pop(v2, 1);
        CHECK(run(v2,_SC(R"SQ(
            class TDefault { weight = 2.75 }
            function test_arena_tables(n) {
                local tables = []
                local total = 0
                for (local k = 0; k < n; ++k) {
                    local t = {}
                    for (local i = 0; i < 80; ++i) {
                        t[i] <- i
                        t[i] <- i + 1
                        total = total + (delete t[i])
                    }
                    t[k] <- ~k
                    tables.append(t)
                }
                for (local k = 0; k < n; ++k) total = total + tables[k][k]
                return total
            }
            function test_arena_length(n) {
                local names = ["abc","d"]
                local entries = []
                entries.append(TDefault())
                if (!n) return entries[0].weight.tointeger()
                return names[n&1].len()
            }
            class TBase {
                x = 0
                constructor(n) { this.x = n }
                function get() { return this.x }
            }
            class TDerived extends TBase {
                constructor(n) { base.constructor(n+1) }
                function get() { return base.get()+2 }
            }
            function test_arena_base(n) {
                local items = []
                for (local k = 0; k < n; ++k) items.append(TDerived(k))
                return items[n-1].get()
            }
            function test_arena_math(n) {
                local a = [1.0, 4.0], b = [3, 5]
                for (local i = 0; i < n; ++i) {
                    a[0] += sqrt(a[1])
                    a[0] -= 0.25
                    a[0] *= 2.0
                    b[0] += b[1]
                    b[0] -= 1
                    b[0] *= 3
                }
                return a[0]+b[0]
            }
            for (local k = 0; k < 4; ++k) {
                if (test_arena_tables(20) != 64590) throw "table growth and tombstones"
                if (test_arena_length(0) != 2 || test_arena_length(1) != 1) throw "guarded delegates"
                if (test_arena_base(8) != 10 || test_arena_math(2) != 89.5) throw "base calls and array arithmetic"
            }
            function test_seq_nested(n) {
                local keys = ["red", "blue", "green"]
                local buckets = {}
                foreach (i, key in keys) {
                    local a = []
                    for (local j = 0; j < n; ++j) a.append(i * 10 + j)
                    buckets[key] <- a
                }
                local sum = 0
                for (local i = 0; i < 3; ++i) {
                    foreach (j, x in buckets[keys[i]]) sum += x + j
                }
                return sum
            }
            function test_seq_churn(n) {
                local names = ["a","b","c","len"]
                local data = {}
                for (local i = 0; i < n; ++i) data[names[i]] <- i+1
                if ("a" in data) delete data[names[0]]
                return data.len()
            }
            function test_seq_mutate(n) {
                local a = [1,2]
                local sum = 0
                foreach (i,v in a) {
                    if (i < n) a.append(i)
                    sum += v
                }
                return sum
            }
            function test_seq_structural() {
                local t = {a=3,b=7}
                local k = "a"
                delete t[k]
                local result = 0
                foreach (key,v in t) result += v
                return result
            }
            function test_seq_mixed() {
                local t = {}
                t[1] <- 3
                local name = "1"
                t[name] <- 5
                return t[1] + t[name]
            }
            function seq_power(x, y) { return pow(x, y) + sin(0) + y.tofloat() }
            function test_seq_pow(n) {
                local sum = 0.0
                for (local i = 0; i < n; ++i) sum += seq_power(i, 3)
                return sum
            }
            class SeqWindow {
                samples = null
                constructor(n) { this.samples = array(n, 2) }
                function eval(i) { return pow(this.samples[i], 3) + sin(0.0) }
            }
            function test_seq_window(n) {
                local window = SeqWindow(n)
                return window.eval(n-1)
            }
            function test_seq_binary(n) {
                local a = [n]
                return pow(2.0, a[0]) + pow(n, 2.0) + pow(3.0, 2.0)
            }
            for (local j = 0; j < 5; ++j) {
                if (test_seq_nested(0) != 0 || test_seq_nested(4) != 156) throw "nested foreach"
                if (test_seq_churn(3) != 2 || test_seq_churn(0) != 0) throw "table length"
                if (test_seq_mutate(40) != 783) throw "foreach reallocation"
                if (test_seq_mixed() != 8 || test_seq_structural() != 7) throw "fallback table shape"
                if (test_seq_pow(4) != 48.0 || test_seq_window(4) != 8.0 || test_seq_binary(3) != 26.0)
                    throw "pure math calls"
            }
            local shadowed = false
            try { test_seq_churn(4) } catch(e) { shadowed = true }
            if (!shadowed) throw "len shadow"
            local saved_pow = pow, saved_array = array
            pow <- function(a,b) { return 4.0 }
            if (test_seq_pow(4) != 28.0 || test_seq_window(4) != 4.0 || test_seq_binary(3) != 12.0)
                throw "math identity"
            pow <- saved_pow
            array <- function(n, x) { return [1,1,1,3] }
            if (test_seq_window(4) != 27.0) throw "constructor fallback"
            array <- saved_array
            seq_other_array <- array
            function test_seq_alias(n) {
                local a = array(n, 2)
                local b = seq_other_array(n, 5)
                return a[n-1] + b[0]
            }
            if (test_seq_alias(4) != 7) throw "second array binding"
            seq_other_array <- function(n, x) { return [9] }
            if (test_seq_alias(4) != 11) throw "independent array rebinding"
            seq_not_callable <- 7
            function test_seq_target(n) {
                local a = [n]
                return seq_not_callable(a[0]) + 1
            }
            local failed_call = false
            try { test_seq_target(2) } catch(e) { failed_call = true }
            if (!failed_call) throw "noncallable root"
            TBase.get <- function() { return 40 }
            if (test_arena_base(8) != 42) throw "base method guard"
            sqrt <- function(x) { return 0.25 }
            if (test_arena_math(1) != 23.0) throw "sqrt guard"
            function scan_bytes(s, cursor) {
                local p = cursor[0]
                if (p >= s.len()) return 0
                cursor[0] = p+1
                return s[p] + scan_bytes(s, cursor)
            }
            function test_arena_string(i, pos) {
                local names = ["a","bc","def"]
                local cursor = [pos]
                return scan_bytes(names[i], cursor)
            }
            function work(buf, n) {
                local t = array(48, n)
                t[47] = buf[0] + t[3]
                buf[0] = t[47]
            }
            function test_arena_frames(n) {
                local buf = [0]
                for (local i = 0; i < n; ++i) work(buf, i)
                return buf[0]
            }
            function make_buffer(x) { return array(42, x) }
            function test_arena_escape(n) {
                local items = []
                for (local i = 0; i < n; ++i) items.append(make_buffer(i))
                return items[0][0] + items[n-1][41]
            }
            function scale_value(x) { return x * 2.0 + 0.5 }
            function test_arena_float_live(n, flag) {
                local a = [1.25, 2.0, 3.5]
                local total = 0.0
                for (local i = 0; i < n; ++i) {
                    local x = a[i % 3]
                    local y = x * x
                    if ((i + flag) & 1) y = x + 0.25
                    a[i % 3] = scale_value(y)
                    total += y + x + a[i % 3]
                }
                return total
            }
            function test_arena_fault(n) {
                local values = []
                for (local i = 0; i < 42; ++i) values.append(TEntry(i, i+1))
                values[1].val = values[0].val + 8
                return values[n].val
            }
            for (local k = 0; k < 4; ++k) {
                if (test_arena_string(0,0) != 97 || test_arena_string(1,0) != 197 ||
                    test_arena_string(2,1) != 203) throw "string views"
                if (test_arena_frames(250) != 31125 || test_arena_escape(90) != 89) throw "array lifetime"
                if (test_arena_fault(1) != 9) throw "field assignment"
                if (test_arena_float_live(11, 0) != 40386.875 ||
                    test_arena_float_live(11, 1) != 12369.25) throw "live floats across branches and calls"
            }
            if (test_arena_string(1,-1) != 296) throw "negative string index"
            local caught = false
            try { test_arena_fault(42) } catch(e) { caught = true }
            if (!caught) throw "bounds replay"
            work <- function(buf, n) { buf[0] = 71 }
            if (test_arena_frames(10) != 71) throw "helper guard"
        )SQ")), "read-only strings, scratch reuse, escaping arrays and guarded replay");
        CHECK(run(v2, _SC(R"SQ(
            function offset_value(x) {
                if (x < 0) return 0
                while (x > 2) --x
                return x
            }
            class WindowA {
                data = null
                constructor(n) { this.data = [n, n+1, n+2] }
                function read(j) {
                    if (j == 4) return this.data[j]
                    return this.data[offset_value(j)] + j
                }
            }
            class WindowB {
                function read(j) {
                    if (j < 0) return 3
                    return offset_value(j)
                }
            }
            function test_method_window(index, x) {
                local items = [WindowA(17), WindowB()]
                local keep = x * 11
                local value = items[index].read(x)
                return keep + value + x
            }
            function test_table_slots(n) {
                local names = ["key", "key\x00x", "other"]
                local first = {}, alias = first
                for (local i = 0; i < 3; ++i) first[names[i]] <- i + 1
                alias[names[1]] <- 5
                local value = delete first[names[0]]
                if (names[0] in alias) return -1
                local saved = alias.len()
                for (local i = 0; i < n; ++i) {
                    local t = {}
                    t[names[1]] <- i
                    value += t[names[1]]
                }
                alias[names[0]] <- value
                alias[names[2]] = first[names[1]] + 1
                return saved*1000 + first.len()*100 + first[names[0]] + alias[names[2]]
            }
            function test_table_32(k) {
                local names = ["a","b","c","d","e","f","g","h","i","j","k","l","m","n","o","p",
                               "q","r","s","t","u","v","w","x","y","z","0","1","2","3","4","5"]
                local t = {}
                for (local i = 0; i < 32; ++i) t[names[i]] <- i+1
                return t[names[k]]
            }
            function test_table_33(k) {
                local names = ["a","b","c","d","e","f","g","h","i","j","k","l","m","n","o","p",
                               "q","r","s","t","u","v","w","x","y","z","0","1","2","3","4","5","6"]
                local t = {}
                for (local i = 0; i < 33; ++i) t[names[i]] <- i+1
                local pair = { a = 9, b = 24 }
                local sum = 0
                foreach (name, value in pair) sum += value
                return t[names[k]] + sum - t.len()
            }
            for (local i = 0; i < 5; ++i) {
                if (test_method_window(0,7) != 110 || test_method_window(0,-1) != 4 ||
                    test_method_window(1,7) != 86 || test_method_window(1,-1) != -9)
                    throw "caller locals and early returns"
                if (test_table_slots(40) != 3087 || test_table_slots(0) != 2307)
                    throw "table count or value after growth and reinsertion"
                if (test_table_32(31) != 32 || test_table_33(32) != 33 ||
                    test_table_32(0) != 1 || test_table_33(0) != 1) throw "literal table capacity"
            }
            local failed = false
            try { test_method_window(0,4) } catch (e) { failed = true }
            if (!failed || test_method_window(1,4) != 50) throw "nested guard replay"
        )SQ")), "nested methods, parameter mutation and literal table capacity");
        sq_pushroottable(v2); sqstd_register_stringlib(v2); sq_pop(v2, 1);
        CHECK(run(v2, _SC(R"SQ(
            function text_find(s, needle, start) {
                local at = s.find(needle, start)
                if (at == null) return 123
                at--
                if (at == null) return 99
                return at
            }
            function text_derived(s) {
                local at = s.find("a")
                if (at == null) return 5
                local a = [0]
                local delta = (a[0] -= at)
                if (delta == null || a[0] == null) return 6
                local negated = -at
                local inverted = ~at
                if (negated == null || inverted == null) return 7
                return delta + negated + inverted
            }
            function text_range(s, a, b) {
                local v = s.slice(a,b)
                local p = v.find("b")
                return (p == null ? 10 : p) + v.len()
            }
            function text_case(s) {
                local a = s.tolower(1, -1)
                local b = a.toupper()
                return (a == "Za\x00bY" ? 1 : 0) + (b == s ? 2 : 0) + b[2]
            }
            function text_copy(n) {
                local saved = []
                local s = "abc"
                for (local i=0; i<n; i++) {
                    local t = s.slice(1) + i.tostring()
                    saved.append(t)
                    s = t + "x"
                }
                return saved[0] == "bc0" ? saved[n-1].len() : -1
            }
            function joined_keys(s) {
                local parts = ["A", s.slice(1), "B"]
                local key = parts.join(":")
                local t = {}
                t[key] <- 17
                local again = "A:" + s.slice(1) + ":B"
                return t[again] + parts.join().len()
            }
            function empty_join() { local a = []; return a.join().len() }
            function anchored_text(s, n) {
                local prefix = s.slice(1) + "?"
                local sum = 0
                for (local i = 0; i < n; ++i) {
                    local tmp = prefix + i.tostring()
                    sum += tmp[0] + tmp[prefix.len()-1]
                }
                return sum
            }
            local big = "a"
            for (local i = 0; i < 14; ++i) big += big
            // Over 64 MiB of temporary bytes. The prefix must survive when
            // the loop reuses its pages and its calls must stay native.
            for (local i = 0; i < 4; ++i)
                if (anchored_text(big, 2) != 320) throw "anchored text warmup"
            if (anchored_text(big, 4200) != 672000) throw "anchored text rewind"
            function held_values(s, n) {
                local t = {}
                local prefix = s.slice(1)
                for (local i = 0; i < n; ++i) {
                    local suffix = i.tostring()
                    t[suffix] <- prefix + suffix
                }
                return t["0"] == "v0" && t["10"] == "v10" && t["511"] == "v511" ? t.len() : -1
            }
            function separate_keys(s) {
                local fixed = {a=3,b=7}
                local strings = {}
                local numbers = {}
                local key = s.slice(1)
                strings[key] <- 11
                numbers[1] <- 17
                local sum = 0
                foreach (name, value in fixed) sum += (name in strings) ? value * strings[name] : value
                return sum + numbers[1]
            }
            function recycle_keys(s) {
                local t = {}
                local total = 0
                for (local i=0; i<256; ++i) {
                    local key = s.slice(0, i)
                    if (key in t) return -1
                    t[key] <- i
                    total += (delete t[key])
                }
                return total + t.len()
            }
            function alias_keys(name) {
                local t = {a = 2}
                local alias = t
                local key = name.slice(1)
                alias[key] <- 4
                local before = t.a
                local gone = delete t[key]
                if (key in alias) return -1
                alias[key] <- gone + 5
                t[key] = t[key] + 1
                return 100 * before + 10 * alias.len() + t[key]
            }
            function binary_keys(s) {
                local t = {}
                t[s.slice(0,3)] <- 11
                t[s.slice(3,6)] <- 23
                t[s.slice(0,0)] <- 5
                return 1000 * t.len() + 10 * t["a\x00x"] + t["a\x00y"] + t[""]
            }
            function churn_keys(n) {
                local t = {}
                for (local i = 0; i < n; ++i) t["group/" + i.tostring()] <- i
                local sum = 0
                for (local i = n - 1; i >= 0; --i) {
                    local key = "group/" + i.tostring()
                    if (!(key in t)) return -1
                    local item = delete t[key]
                    sum += item
                    t[key] <- item + 1
                }
                return sum + t.len() + t["group/0"] + t["group/511"]
            }
            function shadow_len(s) {
                local t = {}
                t[s.slice(1)] <- 3
                return t.len()
            }
            function must_exist(s, mode) {
                local t = {a = 7}
                local k = s.slice(1)
                if (mode == 0) return t[k]
                if (mode == 1) { t[k] = 13; return t.a }
                return delete t[k]
            }
            for (local j = 0; j < 5; ++j) {
                if (joined_keys("!b") != 22 || joined_keys("!a\x00c") != 24 || empty_join() != 0)
                    throw "array joins or a recomputed key"
                if (held_values("!v", 512) != 512) throw "table lost a retained view"
                if (separate_keys("!a") != 57 || separate_keys("!b") != 97)
                    throw "literal iteration or separate integer table"
                if (recycle_keys(big) != 32640) throw "deleted key storage"
                if (alias_keys("!a") != 420 || alias_keys("!z") != 230 || alias_keys("!") != 230)
                    throw "key overwrite, deletion or alias"
                if (binary_keys("a\x00xa\x00y") != 3138) throw "key length or embedded NUL"
                if (churn_keys(512) != 131841) throw "key growth or scratch reset"
                if (shadow_len("!size") != 1 || must_exist("!a",0) != 7 ||
                    must_exist("!a",1) != 13 || must_exist("!a",2) != 7) throw "existing key"
            }
            local missed = 0
            try { shadow_len("!len") } catch(e) { ++missed }
            for (local mode = 0; mode < 3; ++mode) {
                try { must_exist("!not_here",mode) } catch(e) { ++missed }
            }
            if (missed != 4) throw "missing key or len shadow must fail"
            function text_keys(key) {
                local t = {["a\x00x"]=47, ["a\x00y"]=83, a=19}
                local v = key.slice(1)
                if (v in t) return t[v]
                return -1
            }
            function text_parts(s, skip) {
                local a = split(s, ",;", skip)
                local b = a.join("::")
                return a.len()*100 + b.len()*10 + a[0].len()
            }
            function text_default_join(s) {
                local parts = split(s, ",")
                return parts.join().len()
            }
            function text_pages(n) {
                local total = 0
                for (local i=0; i<n; ++i) {
                    local s = "a,b,"
                    for (local j=0; j<9; ++j) s = s + s
                    local parts = split(s, ",")
                    total += parts.join(",").len()
                }
                return total
            }
            function text_loop(n) {
                local total = 0
                local cases = ["Abc","xyz"]
                for (local i=0; i<n; ++i) {
                    local p = cases[i&1].slice(1,3)
                    local q = p + p.toupper()
                    total += q[0] + q[3]
                }
                return total
            }
            function text_signed(n) {
                local v = n.tostring()
                return v == "-9223372036854775808" ? v.len() : 0
            }
            for (local j=0; j<4; ++j) {
                if (text_find("abc","a",0) != -1 || text_find("ba","a",0) != 0 ||
                    text_find("abc","",3) != 123 || text_find("abc","x",-1) != 123 ||
                    text_find("a\x00bx","bx",0) != 123 || text_find("a\x00bx","bx",2) != 1 ||
                    text_find("abc","b\x00x",0) != 0 || text_find("abc","",1) != 0 ||
                    text_find("aabc","ab",0) != 0 || text_derived("a") != -1 ||
                    text_derived("ba") != -4 || text_derived("b") != 5)
                    throw "string search and null index"
                if (text_range("aab",0,2) != 12 || text_range("abb",-2,-1) != 1 ||
                    text_range("aab",1,1) != 10) throw "slice boundaries"
                if (text_case("ZA\x00BY") != 3 || text_signed(-9223372036854775807-1) != 20)
                    throw "byte case conversion or signed minimum"
                if (text_copy(120) != 252) throw "string alias across allocation"
                if (text_keys("-a\x00x") != 47 || text_keys("-a\x00y") != 83 ||
                    text_keys("-a") != 19 || text_keys("-z") != -1) throw "dynamic table key"
                if (text_parts(",a;;b,\x00c", false) != 480 || text_parts(",a;;b,", true) != 241 ||
                    text_default_join("a,b,") != 3 || text_default_join("") != 0) throw "split semantics"
                if (text_loop(500) != 94000) throw "reused string storage"
            }
            if (text_pages(1600) != 3275200 || text_pages(1600) != 3275200)
                throw "multi-page string rewind"
            local caught = 0
            try { text_range("aa",2,1) } catch(e) { if (e == "wrong indexes") caught++ }
            try { text_range("aa",-3,1) } catch(e) { if (e == "slice out of range") caught++ }
            if (caught != 2) throw "slice errors"
            split <- function(s, sep) { return ["restored"] }
            if (text_default_join("a,b,") != 8) throw "split binding"
        )SQ")), "private string views, search, keys, case conversion, split and join");
        sq_getdefaultdelegate(v2, OT_STRING);
        sq_pushstring(v2, _SC("find"), -1); sq_newclosure(v2, fake_length, 0); sq_rawset(v2, -3); sq_pop(v2, 1);
        CHECK(run(v2, _SC("if (text_find(\"abc\",\"a\",0) != 8) throw 1")), "rebound string find");
        if(enabled) {
            for(const char *name : {"joined_keys","empty_join","anchored_text","alias_keys","binary_keys",
                                    "held_values","separate_keys","recycle_keys","churn_keys","shadow_len","must_exist",
                                    "text_find","text_range","text_case","text_copy","text_keys",
                                    "text_parts","text_default_join","text_loop","text_signed",
                                    "text_derived","text_pages"}) {
                auto o = observe(v2,name);
                if(o.compilation.backend != SQ_JIT_BACKEND_X64 || o.frame.successes == 0) {
                    scprintf(_SC("FAIL: %s never ran on x64\n"), name);
                    ++failures;
                }
            }
            for(const char *name : {"text_find","text_range","text_default_join","shadow_len","must_exist"})
                CHECK(observe(v2,name).frame.guard_failures > 0, "string guard must replay");
            CHECK(observe(v2,"anchored_text").frame.guard_failures == 0, "temporary text exhausted arena");
        }
        sq_getdefaultdelegate(v2, OT_ARRAY);
        sq_pushstring(v2, _SC("join"), -1); sq_newclosure(v2, fake_join, 0); sq_rawset(v2, -3); sq_pop(v2, 1);
        CHECK(run(v2, _SC("if (empty_join() != 7) throw \"stale join delegate\"")), "rebound array join");
        if(enabled) CHECK(observe(v2,"empty_join").frame.guard_failures > 0, "join guard must replay");
        sq_getdefaultdelegate(v2, OT_STRING);
        sq_pushstring(v2, _SC("len"), -1); sq_newclosure(v2, fake_length, 0); sq_rawset(v2, -3); sq_pop(v2, 1);
        CHECK(run(v2, _SC("if (test_arena_length(1) != 9) throw 1")), "rebound string length");
        sq_getdefaultdelegate(v2, OT_FLOAT);
        sq_pushstring(v2, _SC("tointeger"), -1); sq_newclosure(v2, fake_length, 0); sq_rawset(v2, -3); sq_pop(v2, 1);
        CHECK(run(v2, _SC("if (test_arena_cast(3.5) != 9) throw 1")), "rebound numeric conversion");
        if(enabled) {
            for(const char *name : {"test_seq_nested","test_seq_mutate","test_seq_binary",
                                    "test_method_window","test_table_slots","test_table_32","test_table_33",
                                    "test_seq_window","test_seq_pow","test_seq_churn",
                                    "test_arena_tables","test_arena_length","test_arena_string","test_arena_frames","test_arena_escape","test_arena_fault",
                                    "test_arena_base","test_arena_math","test_arena_float_live",
                                    "test_arena_depth","test_arena_alias","test_mutual_rec","test_void_rec_arr"}) {
                const auto o = observe(v2, name);
                if(o.compilation.backend != SQ_JIT_BACKEND_X64 || o.frame.successes == 0) {
                    scprintf(_SC("FAIL: %s never ran on x64\n"), name);
                    ++failures;
                }
            }
            for(const char *name : {"test_seq_window","test_seq_pow","test_seq_churn","test_seq_binary",
                                    "test_method_window",
                                    "test_arena_cast","test_arena_length","test_arena_string","test_arena_frames","test_arena_fault",
                                    "test_arena_base","test_arena_math",
                                    "test_arena_depth","test_arena_alias"}) {
                if(observe(v2, name).frame.guard_failures == 0) {
                    scprintf(_SC("FAIL: %s never took its expected guard\n"), name);
                    ++failures;
                }
            }
        }
#endif
#if SQJIT_HAS_X64_NATIVE || defined(SQJIT_BACKEND_LLVM)
        if(enabled) {
            const SQChar *native_fns[] = {
                _SC("test_seq_walk"),
#ifdef SQJIT_BACKEND_LLVM
                _SC("test_def_var"), _SC("test_try_catch"), _SC("test_mutual_rec"),
                _SC("test_void_rec_arr"), _SC("test_foreach_tables_2d"), _SC("test_proxy_delegate"),
                _SC("test_gen_stream"), _SC("test_array_ho"), _SC("test_closures"),
#endif
                _SC("test_arena_growth"), _SC("test_arena_cast"),
                _SC("test_arena_bst"), _SC("test_arena_ast"), _SC("test_arena_scene"),
                _SC("test_arena_table"), _SC("test_arena_sort"), _SC("test_arena_truth")
            };
            for(size_t fi = 0; fi < sizeof(native_fns) / sizeof(native_fns[0]); ++fi) {
                auto o = observe(v2, native_fns[fi]);
                if(!(o.compilation.compiled && o.compilation.backend == (SQJIT_HAS_X64_NATIVE ? SQ_JIT_BACKEND_X64 : SQ_JIT_BACKEND_LLVM) && o.frame.successes > 0)) {
                    scprintf(_SC("FAIL: %s did not compile/run natively (compiled=%d backend=%d succ=%lld)\n"),
                             native_fns[fi], (int)o.compilation.compiled, (int)o.compilation.backend, (long long)o.frame.successes);
                    ++failures;
                }
            }
            // Verify notifyallexceptions(true) invalidates static try/catch native execution cleanly.
            sq_notifyallexceptions(v2, SQTrue);
            CHECK(run(v2,_SC(R"SQ(
                local errors = 0
                seterrorhandler(function(e) { errors++ })
                if (test_try_catch(8) != 88) throw "test_try_catch with notifyallexceptions";
                if (errors != 2) throw "notifyallexceptions did not fire";
            )SQ")), "try/catch notifyallexceptions guard invalidation");
            sq_notifyallexceptions(v2, SQFalse);
        }
#endif
        sq_close(v2);
    }
    return failures?1:0;
}
