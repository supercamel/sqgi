/* Unit and stress tests for the general-purpose speculative LLVM JIT tier.
 * Verifies escaping/persistent heap objects, polymorphic dispatch, feedback-widened
 * recompilation, multi-level speculative inlining & deoptimization, epoch invalidation,
 * exception unwinding, deep recursion, release hooks, and weakref semantics.
 */
#include "sqpcheader.h"
#include "sqvm.h"
#include "sqtable.h"
#include "sqclass.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqstring.h"
#include "jit/sqjit.h"
#include "jit/sqjit_backend.h"
#include "jit/sqjit_context.h"
#include "jit/sqjit_observe.h"
#include "sqstdmath.h"
#include <stdio.h>
#include <cmath>
#include <string>

#define CHECK(c, text) do { if(!(c)) { fprintf(stderr, "FAIL: %s\n", text); ++failures; } } while(0)

static bool run(SQVM *v, const SQChar *source)
{
    SQInteger top = sq_gettop(v);
    bool ok = SQ_SUCCEEDED(sq_compilebuffer(v, source, scstrlen(source), _SC("jit-general"), SQTrue));
    if(ok) {
        sq_pushroottable(v);
        ok = SQ_SUCCEEDED(sq_call(v, 1, SQFalse, SQFalse));
    }
    if(!ok) {
        sq_getlasterror(v);
        const SQChar *err = NULL;
        if(SQ_SUCCEEDED(sq_getstring(v, -1, &err))) {
            fprintf(stderr, "script error: %s\n", err);
        }
    }
    sq_settop(v, top);
    return ok;
}

static SQFunctionProto *find_proto(SQVM *v, const SQChar *name)
{
    SQObjectPtr obj;
    if(!_table(v->_roottable)->Get(SQObjectPtr(SQString::Create(v->_sharedstate, name)), obj))
        return NULL;
    if(sq_type(obj) != OT_CLOSURE) return NULL;
    return _closure(obj)->_function;
}

static int g_release_count = 0;
static SQInteger test_release_hook(SQUserPointer, SQInteger)
{
    g_release_count++;
    return 0;
}

static SQInteger native_make_ud(HSQUIRRELVM v)
{
    sq_newuserdata(v, sizeof(int));
    sq_setreleasehook(v, -1, test_release_hook);
    return 1;
}

static SQInteger native_get_arr_delegate(HSQUIRRELVM v)
{
    sq_getdefaultdelegate(v, OT_ARRAY);
    return 1;
}

int main()
{
    int failures = 0;

    // 1. Escaping persistent heap objects (scene graph, BST, LRU, poly AST, closure event bus,
    //    mixed OO+strings, deep method chain): verify general-tier compilation & exact parity vs JIT=0.
    {
        SQVM *v_jit = sq_open(128);
        SQVM *v_int = sq_open(128);
        CHECK(v_jit && v_int, "open VMs for parity test");
        SQJitContext &cj = sqjit_context(v_jit->_sharedstate);
        SQJitContext &ci = sqjit_context(v_int->_sharedstate);
        cj.enabled = true; cj.precise_exits = true; cj.threshold = 8;
        ci.enabled = false;
        sqjit_observe_enable(v_jit);

        const SQChar *script = _SC(R"SQ(
            // Persistent escaping graph & method chain
            class Acc {
                bal = 0; fee = 1; tx = 0
                constructor(b, f) { this.bal = b; this.fee = f; this.tx = 0 }
                function cfee(a) { return this.fee + (a >> 4) }
                function debit(a) {
                    local f = this.cfee(a)
                    this.bal = (this.bal - a - f) & 0x3fffffff
                    this.tx = this.tx + 1
                    return f
                }
                function credit(a) {
                    this.bal = (this.bal + a) & 0x3fffffff
                    this.tx = this.tx + 1
                    return this.bal
                }
            }
            class Ledger {
                accs = null; fees = 0
                constructor() { this.accs = [Acc(1000, 1), Acc(2000, 2), Acc(3000, 1), Acc(4000, 3)]; this.fees = 0 }
                function xfer(i, j, a) {
                    local f = this.accs[i].debit(a)
                    this.fees = (this.fees + f) & 0x3fffffff
                    return (this.accs[j].credit(a) + this.fees) & 0x3fffffff
                }
            }
            function step_chain(l, i) { return l.xfer(i & 3, (i + 1) & 3, ((i * 7 + 5) & 63) + 1) }

            // Escaping polymorphic AST (5 subclasses)
            class Ast { function eval(x) { return 0 } }
            class K extends Ast { v = 0; constructor(v) { this.v = v } function eval(x) { return this.v } }
            class V extends Ast { s = 1; constructor(s) { this.s = s } function eval(x) { return x * this.s } }
            class A extends Ast { l = null; r = null; constructor(l, r) { this.l = l; this.r = r } function eval(x) { return this.l.eval(x) + this.r.eval(x) } }
            class S extends Ast { l = null; r = null; constructor(l, r) { this.l = l; this.r = r } function eval(x) { return this.l.eval(x) - this.r.eval(x) } }
            class M extends Ast { l = null; r = null; constructor(l, r) { this.l = l; this.r = r } function eval(x) { return (this.l.eval(x) * this.r.eval(x)) & 0x3fffffff } }
            function step_ast(root, i) { return root.eval((i & 31) - 8) & 0x3fffffff }

            // Escaping closure event bus (4 distinct closures sharing 1 proto)
            function make_h(seed, mult) {
                local acc = seed
                return function(x) { acc = (acc * mult + x + 17) & 0x3fffffff; return acc }
            }
            class Bus {
                hs = null
                constructor() { this.hs = [make_h(3,5), make_h(7,3), make_h(11,7), make_h(13,9)] }
                function emit(ch, p) { local fn = this.hs[ch]; return fn(p) }
            }
            function step_bus(b, i) { return b.emit(i & 3, (i * 7 + 3) & 255) }

            // Escaping recursive scene graph (float fields + children array)
            class Node {
                lx = 0.0; ly = 0.0; wx = 0.0; wy = 0.0; ch = null
                constructor(lx, ly) { this.lx = lx; this.ly = ly; this.ch = [] }
                function add(c) { this.ch.append(c); return c }
                function upd(px, py) {
                    this.wx = px + this.lx; this.wy = py + this.ly
                    local s = this.wx * 0.5 + this.wy * 0.25
                    for (local i = 0; i < this.ch.len(); i++) s = s + this.ch[i].upd(this.wx, this.wy)
                    return s
                }
            }
            function step_scene(r, i) {
                r.lx = ((i & 7) - 3).tofloat() * 0.25
                return r.upd(0.0, 0.0)
            }

            local lg = Ledger()
            local ast = M(S(A(V(2), K(5)), S(V(3), K(1))), A(M(V(1), K(4)), A(V(2), K(7))))
            local bus = Bus()
            local root = Node(1.0, -0.5)
            for (local b = 0; b < 3; b++) {
                local br = root.add(Node(0.5, 0.25))
                for (local l = 0; l < 2; l++) br.add(Node(0.125, -0.125))
            }

            local c1 = 0, c2 = 0, c3 = 0, c4 = 0.0
            for (local i = 0; i < 64; i++) {
                c1 = (c1 + step_chain(lg, i)) & 0x3fffffff
                c2 = (c2 + step_ast(ast, i)) & 0x3fffffff
                c3 = (c3 + step_bus(bus, i)) & 0x3fffffff
                c4 = c4 + step_scene(root, i)
            }
            RES_C1 <- c1; RES_C2 <- c2; RES_C3 <- c3; RES_C4 <- c4; RES_TX <- lg.accs[0].tx
        )SQ");

        CHECK(run(v_jit, script), "run persistent workloads with JIT");
        CHECK(run(v_int, script), "run persistent workloads with interpreter");

        auto get_i = [](SQVM *v, const SQChar *k) -> SQInteger {
            SQObjectPtr o; _table(v->_roottable)->Get(SQObjectPtr(SQString::Create(v->_sharedstate, k)), o);
            return _integer(o);
        };
        auto get_f = [](SQVM *v, const SQChar *k) -> SQFloat {
            SQObjectPtr o; _table(v->_roottable)->Get(SQObjectPtr(SQString::Create(v->_sharedstate, k)), o);
            return _float(o);
        };
        CHECK(get_i(v_jit, _SC("RES_C1")) == get_i(v_int, _SC("RES_C1")), "method chain checksum parity");
        CHECK(get_i(v_jit, _SC("RES_C2")) == get_i(v_int, _SC("RES_C2")), "poly AST checksum parity");
        CHECK(get_i(v_jit, _SC("RES_C3")) == get_i(v_int, _SC("RES_C3")), "closure event bus checksum parity");
        CHECK(std::fabs(get_f(v_jit, _SC("RES_C4")) - get_f(v_int, _SC("RES_C4"))) < 1e-9, "scene graph float parity");
        CHECK(get_i(v_jit, _SC("RES_TX")) == get_i(v_int, _SC("RES_TX")), "escaped heap state mutation parity");

        for(const SQChar *fn : {_SC("step_chain"), _SC("step_ast"), _SC("step_bus"), _SC("step_scene")}) {
            SQFunctionProto *fp = find_proto(v_jit, fn);
            CHECK(fp && fp->_jit && fp->_jit->_entry && fp->_jit->_entry->_general_tier &&
                  fp->_jit->_entry->_direct_entry != NULL, "persistent step compiled in general tier with direct_entry");
        }
        sq_close(v_jit);
        sq_close(v_int);
    }

    // 2. Mid-loop type widening (int -> float -> string) with side-effect witness & feedback recompilation!
    {
        SQVM *v = sq_open(128);
        SQJitContext &ctx = sqjit_context(v->_sharedstate);
        ctx.enabled = true; ctx.precise_exits = true; ctx.threshold = 4;
        CHECK(run(v, _SC(R"SQ(
            class Box { val = 0; writes = 0; constructor(v) { this.val = v; this.writes = 0 } }
            function mutate_and_add(b, x) {
                b.writes = b.writes + 1
                return b.val + x
            }
            local bi = Box(10)
            for (local i = 0; i < 12; i++) {
                if (mutate_and_add(bi, i) != 10 + i) throw "int phase"
            }
            // Now widen to float mid-run: must deopt cleanly with EXACTLY 1 write increment!
            local bf = Box(1.5)
            local rf = mutate_and_add(bf, 2)
            if (rf != 3.5 || bf.writes != 1) throw "float deopt write count"
            // Now widen to string: must deopt cleanly with EXACTLY 1 write increment!
            local bs = Box("hi:")
            for (local i = 0; i < 8; i++) {
                local rs = mutate_and_add(bs, i)
                if (rs != ("hi:" + i.tostring())) throw "string widen"
            }
            if (bs.writes != 8) throw "string write count: " + bs.writes
            if (bi.writes != 12) throw "int write count"
        )SQ")), "mid-loop type widening (int -> float -> string) preserves exact side-effects");
        SQFunctionProto *fp = find_proto(v, _SC("mutate_and_add"));
        CHECK(fp && fp->_jit && fp->_jit->_compile_gen >= 1, "type widening triggered feedback-widened recompilation");
        sq_close(v);
    }

    // 3. Mid-loop polymorphic class injection (warm on 2 subclasses, then inject 3rd, 4th, 5th!)
    {
        SQVM *v = sq_open(128);
        SQJitContext &ctx = sqjit_context(v->_sharedstate);
        ctx.enabled = true; ctx.precise_exits = true; ctx.threshold = 4;
        CHECK(run(v, _SC(R"SQ(
            class Base { x = 0; constructor(x) { this.x = x } function get_v() { return this.x } }
            class Sub1 extends Base { function get_v() { return this.x + 1 } }
            class Sub2 extends Base { function get_v() { return this.x + 2 } }
            class Sub3 extends Base { a = 0; function get_v() { return this.x + 3 } }
            class Sub4 extends Base { a = 0; b = 0; function get_v() { return this.x + 4 } }
            class Sub5 extends Base { a = 0; b = 0; c = 0; function get_v() { return this.x + 5 } }
            function call_poly(o) { return o.get_v() + o.x }
            local a1 = Sub1(10), a2 = Sub2(20), a3 = Sub3(30), a4 = Sub4(40), a5 = Sub5(50)
            for (local i = 0; i < 16; i++) {
                if (call_poly(i & 1 ? a1 : a2) != (i & 1 ? 21 : 42)) throw "poly 2"
            }
            // Inject 3rd, 4th, 5th classes after JIT compilation!
            for (local i = 0; i < 12; i++) {
                if (call_poly(a3) != 63) throw "poly 3"
                if (call_poly(a4) != 84) throw "poly 4"
                if (call_poly(a5) != 105) throw "poly 5"
            }
        )SQ")), "mid-loop polymorphic class injection (2 -> 5 subclasses)");
        sq_close(v);
    }

    // 4. Class method mutation & default-delegate mutation epoch invalidation!
    {
        SQVM *v = sq_open(128);
        SQJitContext &ctx = sqjit_context(v->_sharedstate);
        ctx.enabled = true; ctx.precise_exits = true; ctx.threshold = 4;
        sq_pushroottable(v);
        sq_pushstring(v, _SC("get_arr_del"), -1);
        sq_newclosure(v, native_get_arr_delegate, 0);
        sq_newslot(v, -3, SQFalse);
        sq_pop(v, 1);
        CHECK(run(v, _SC(R"SQ(
            class Greeter {
                n = 0
                constructor(n) { this.n = n }
                function compute(x) { return this.n + x }
            }
            function run_greet(g, x) { return g.compute(x) * 2 }
            local g = Greeter(5)
            for (local i = 0; i < 16; i++) {
                if (run_greet(g, i) != (5 + i) * 2) throw "pre-mutation"
            }
            // Mutate method on locked class -> must immediately invalidate via _jit_class_epoch!
            Greeter.compute <- function(x) { return this.n * 10 + x }
            for (local i = 0; i < 16; i++) {
                if (run_greet(g, i) != (50 + i) * 2) throw "post-mutation"
            }
            // Mutate array default delegate .len -> must immediately invalidate CS_LEN!
            function get_len(arr) { return arr.len() }
            local arr = [1, 2, 3]
            for (local i = 0; i < 16; i++) {
                if (get_len(arr) != 3) throw "pre-delegate"
            }
            local del = get_arr_del()
            local old_len = del.len
            del.len <- function() { return 999 }
            local mutated = get_len(arr)
            del.len <- old_len
            if (mutated != 999) throw "post-delegate got " + mutated
            if (get_len(arr) != 3) throw "restored-delegate"
        )SQ")), "class method and default-delegate mutation immediate epoch invalidation");
        sq_close(v);
    }

    // 5. Deoptimization inside multi-level speculatively inlined callees (both _OP_CALL and _OP_TAILCALL)
    //    plus exception throw from inside an inlined callee caught by caller try/catch!
    {
        SQVM *v = sq_open(128);
        SQJitContext &ctx = sqjit_context(v->_sharedstate);
        ctx.enabled = true; ctx.precise_exits = true; ctx.threshold = 4;
        CHECK(run(v, _SC(R"SQ(
            class Chain {
                hits = 0; scale = 2
                function leaf(x) {
                    this.hits = this.hits + 1
                    if (x == "boom") throw "leaf_boom"
                    return x + this.scale
                }
                function mid(x) {
                    local r = this.leaf(x)
                    return r + 10
                }
                function top_tail(x) {
                    return this.mid(x)
                }
            }
            function outer_call(c, x) {
                return c.top_tail(x)
            }
            local c = Chain()
            for (local i = 0; i < 16; i++) {
                if (outer_call(c, i) != i + 12) throw "warm inline"
            }
            if (c.hits != 16) throw "warm hits"
            // Trigger type deopt at depth 3 (inside inlined leaf!) with float & string:
            local rf = outer_call(c, 1.5)
            if (rf != 13.5 || c.hits != 17) throw "inlined float deopt"
            local rs = outer_call(c, "s:")
            if (rs != "s:210" || c.hits != 18) throw "inlined string deopt"
            // Trigger throw from inside inlined leaf caught by caller try/catch!
            local caught = ""
            try {
                outer_call(c, "boom")
            } catch (e) {
                caught = e
            }
            if (caught != "leaf_boom" || c.hits != 19) throw "inlined throw catch"
        )SQ")), "multi-level inlined deopt and exception unwinding preserve exact side-effects");
        sq_close(v);
    }

    // 6. Deep recursion triggering GrowCallStack (initial stack=32!)
    {
        SQVM *v = sq_open(32);
        SQJitContext &ctx = sqjit_context(v->_sharedstate);
        ctx.enabled = true; ctx.precise_exits = true; ctx.threshold = 4;
        CHECK(run(v, _SC(R"SQ(
            class Counter {
                acc = 0
                function sum_down(n) {
                    if (n <= 0) return 0
                    this.acc = this.acc + 1
                    return n + this.sum_down(n - 1)
                }
            }
            local c = Counter()
            for (local w = 0; w < 6; w++) {
                c.acc = 0
                local r = c.sum_down(60)
                if (r != 1830 || c.acc != 60) throw "deep rec mismatch: " + r + "/" + c.acc
            }
        )SQ")), "deep recursion triggers GrowCallStack safely without corruption");
        sq_close(v);
    }

    // 7. Weakref dereferencing & userdata release hooks on escaping instances!
    {
        SQVM *v = sq_open(64);
        SQJitContext &ctx = sqjit_context(v->_sharedstate);
        ctx.enabled = true; ctx.precise_exits = true; ctx.threshold = 4;
        sq_pushroottable(v);
        sq_pushstring(v, _SC("make_ud"), -1);
        sq_newclosure(v, native_make_ud, 0);
        sq_newslot(v, -3, SQFalse);
        sq_pop(v, 1);

        g_release_count = 0;
        CHECK(run(v, _SC(R"SQ(
            class Holder { ref = null }
            function read_ref(h) { return h.ref }
            function clear_ref(h) { h.ref = null }
            local h = Holder()
            local target = { v = 42 }
            h.ref = target.weakref()
            for (local i = 0; i < 16; i++) {
                local r = read_ref(h)
                if (r == null || r.v != 42) throw "weakref live read"
            }
            target = null
            if (read_ref(h) != null) throw "weakref dead read"

            // Release hook firing on field overwrite in JIT
            for (local i = 0; i < 16; i++) {
                h.ref = make_ud()
                clear_ref(h)
            }
        )SQ")), "weakref auto-deref and userdata release hook in general tier");
        CHECK(g_release_count == 16, "all 16 userdata release hooks fired exactly once");
        sq_close(v);
    }

    // 8. Regression: outer PREPCALLK on temporary receiver with nested deopt-capable arg evaluation
    //    plus boxed float.tofloat() and int.tointeger() fast paths.
    {
        SQVM *v = sq_open(64);
        SQJitContext &ctx = sqjit_context(v->_sharedstate);
        ctx.enabled = true; ctx.precise_exits = true; ctx.threshold = 4;
        CHECK(run(v, _SC(R"SQ(
            class Vec {
                x = 0.0
                constructor(x) { this.x = x }
                function scale(s) { return Vec(this.x * s) }
            }
            function make_pair() {
                return { axis = Vec(2.0), angle = 6.0 }
            }
            function run_tail(dt) {
                local aa = make_pair()
                return aa.axis.scale(aa.angle / dt.tofloat())
            }
            function run_call_deopt(x, y) {
                local aa = make_pair()
                // Force an inner deopt when y switches from int -> float -> string-converted-via-helper
                local s = (y == null) ? 1.0 : (x.tointeger() + y.tofloat())
                local r = aa.axis.scale(s)
                return r.x
            }
            for (local i = 0; i < 16; i++) {
                local r = run_tail(2.0)
                if (r.x != 6.0) throw "tail float tofloat mismatch: " + r.x
                local r2 = run_tail(3)
                if (r2.x != 4.0) throw "tail int tofloat mismatch: " + r2.x
            }
            // Warm with int x and int y, then trigger boxed float/int/deopt transitions inside arg eval
            for (local i = 0; i < 16; i++) {
                if (run_call_deopt(2, 3) != 10.0) throw "warm call_deopt"
            }
            if (run_call_deopt(2.9, 1.5) != 7.0) throw "float/float call_deopt"
            if (run_call_deopt(4, "2.5") != 13.0) throw "string tofloat deopt between outer prepcall and call"
        )SQ")), "outer PREPCALLK survives inner deopt and boxed tofloat/tointeger");
        sq_close(v);
    }

    // 9. Compound arithmetic (_OP_COMPARITH), native math (float + int), MT_GET/MT_SET
    //    field fast paths & MtGetIgnoresString, inlined constructors with defaults &
    //    typeof/null folding, operator metamethods (_add/_sub/_mul), and freelist recycling.
    {
        SQVM *v = sq_open(128);
        SQJitContext &ctx = sqjit_context(v->_sharedstate);
        ctx.enabled = true; ctx.precise_exits = true; ctx.threshold = 4;
        sq_pushroottable(v);
        sqstd_register_mathlib(v);
        sq_pop(v, 1);
        CHECK(run(v, _SC(R"SQ(
            class Vec3 {
                _x = 0.0; _y = 0.0; _z = 0.0; _w = 0.0; _dim = 3
                constructor(x = 0.0, y = 0.0, z = 0.0, w = null, dim = 3) {
                    if (typeof(x) == "array") {
                        this._dim = x.len()
                        this._x = x[0].tofloat()
                        this._y = x[1].tofloat()
                        this._z = x[2].tofloat()
                    } else {
                        this._x = x.tofloat()
                        this._y = y.tofloat()
                        this._z = z.tofloat()
                        if (w != null) {
                            this._w = w.tofloat()
                            this._dim = 4
                        } else {
                            this._w = 0.0
                            this._dim = dim
                        }
                    }
                }
                function _get(idx) {
                    if (typeof(idx) == "integer") {
                        if (idx == 0) return this._x
                        if (idx == 1) return this._y
                        if (idx == 2) return this._z
                        throw "oob"
                    }
                    throw null
                }
                function _set(idx, val) {
                    if (typeof(idx) == "integer") {
                        if (idx == 0) { this._x = val.tofloat(); return val }
                        throw "oob"
                    }
                    throw null
                }
                function mag() { return sqrt(this._x * this._x + this._y * this._y + this._z * this._z) }
                function add(o) { return Vec3(this._x + o._x, this._y + o._y, this._z + o._z) }
                function _add(o) { return this.add(o) }
                function scale(s) { return Vec3(this._x * s, this._y * s, this._z * s) }
                function accum(dx, dy) {
                    this._x += dx
                    this._y *= dy
                    return this._x + this._y
                }
            }
            // Also verify a class whose _get DOES handle string keys is NOT skipped!
            local dyn_hits = 0
            class DynGet {
                val = 10
                function _get(k) {
                    if (k == "magic") { dyn_hits++; return this.val + 5 }
                    throw null
                }
            }
            function step_math(a, b, n) {
                local s = max(1, ceil(n.tofloat() * 0.5).tointeger())
                local c = clamp(s, 1, 10)
                local v = (a + b).scale(0.5)
                local m = v.mag()
                local cl = clamp(m, 0.0, 100.0)
                local h = hypot(v._x, v._y)
                local f = isfinite(h) && !isnan(h) ? 1.0 : 0.0
                return cl + h + c.tofloat() + f + abs(-3)
            }
            function read_dyn(d) { return d.magic + d.val }
            local a = Vec3(3.0, 4.0, 0.0)
            local b = Vec3(3.0, 4.0, 0.0)
            local d = DynGet()
            for (local i = 0; i < 32; i++) {
                local r = step_math(a, b, 4)
                if (fabs(r - (5.0 + 5.0 + 2.0 + 1.0 + 3.0)) > 1e-9) throw "step_math mismatch: " + r
                if (a[0] != 3.0 || a[1] != 4.0) throw "int _get mismatch"
                if (read_dyn(d) != 25) throw "DynGet mismatch"
            }
            if (dyn_hits != 32) throw "DynGet._get skipped: " + dyn_hits
            // Exercise _OP_COMPARITH, array constructor path, and 4D w!=null path
            local acc = Vec3(1.0, 2.0, 3.0)
            for (local i = 0; i < 16; i++) acc.accum(0.5, 1.0)
            if (fabs(acc._x - 9.0) > 1e-9 || fabs(acc._y - 2.0) > 1e-9) throw "comparith mismatch"
            local va = Vec3([7.0, 8.0, 9.0])
            if (va._x != 7.0 || va._z != 9.0) throw "array ctor mismatch"
            local v4 = Vec3(1.0, 2.0, 3.0, 4.0)
            if (v4._dim != 4 || v4._w != 4.0) throw "4d ctor mismatch"
            // Nested array-holding instances to stress freelist recycling
            class Node { arr = null; constructor(a) { this.arr = a } }
            for (local i = 0; i < 64; i++) {
                local n = Node([Node([Node([])])])
            }
        )SQ")), "comparith, native math, MT_GET/MT_SET fields, ctor/operator inlining, and freelist");
        sq_close(v);
    }

    // Group 10: VInst SROA (scalar replacement of virtual instances, aliasing identity, cold deopt, replayable PREPCALLK)
    {
        SQVM *v = sq_open(128);
        SQJitContext &ctx = sqjit_context(v->_sharedstate);
        ctx.enabled = true; ctx.precise_exits = true; ctx.threshold = 4;
        sq_pushroottable(v);
        sqstd_register_mathlib(v);
        sq_pop(v, 1);
        CHECK(run(v, _SC(R"SQ(
            class SroaVec {
                _x = 0.0
                _y = 0.0
                _z = 0.0
                _dim = 3
                constructor(x = 0.0, y = 0.0, z = 0.0, dim = 3) {
                    this._x = x.tofloat()
                    this._y = y.tofloat()
                    this._z = z.tofloat()
                    this._dim = dim
                }
                function _get(idx) {
                    if (typeof(idx) == "integer") {
                        if (idx == 0) return this._x
                        if (idx == 1) return this._y
                        return this._z
                    }
                    throw null
                }
                function scale(s) {
                    local sf = s.tofloat()
                    if (this._dim == 3) return SroaVec(this._x * sf, this._y * sf, this._z * sf)
                    return SroaVec(this._x * sf, this._y * sf, 0.0, this._dim)
                }
                function add(o) {
                    if (this._dim == 3) return SroaVec(this._x + o._x, this._y + o._y, this._z + o._z)
                    return SroaVec(this._x + o._x, this._y + o._y, 0.0, this._dim)
                }
                function _add(o) { return this.add(o) }
            }

            // 1. Non-escaping chained temporaries + virtual identity checks
            function sroa_chain(a, b, flag) {
                local t = (a + b).scale(0.5)
                local alias = t
                if (t != alias) throw "alias identity failed"
                if (t == null) throw "vinst null check failed"
                if (t == a) throw "distinct vinst == heap failed"
                if (!t) throw "vinst truthiness failed"
                if (flag) {
                    t._x = t._x + 1.0
                }
                return alias._x + t._y + t._z
            }

            // 2. Partial escape with aliasing identity preservation
            function sroa_escape(sink, x, y, do_escape) {
                local a = SroaVec(x, y, 3.0)
                local b = a
                if (do_escape) {
                    sink.append(a)
                    b._x = b._x + 10.0
                }
                return a._x + b._y
            }

            // 3. Cold deopt while live VInst + alias exist across deopt point
            function sroa_deopt(a, b, probe) {
                local v = (a + b).scale(2.0)
                local alias = v
                // Probe expects int during warmup, then receives string to trigger cold deopt!
                local extra = (probe + 1)
                if (v != alias) throw "deopt alias identity broken"
                alias._y = alias._y + 5.0
                return v._x + v._y + (typeof(extra) == "integer" ? extra.tofloat() : 100.0)
            }

            local v1 = SroaVec(2.0, 4.0, 6.0)
            local v2 = SroaVec(4.0, 6.0, 8.0)
            for (local i = 0; i < 32; i++) {
                local r1 = sroa_chain(v1, v2, (i & 1) == 0)
                local exp1 = ((i & 1) == 0) ? (4.0 + 5.0 + 7.0) : (3.0 + 5.0 + 7.0)
                if (fabs(r1 - exp1) > 1e-9) throw "sroa_chain mismatch: " + r1
            }

            local sink = []
            for (local i = 0; i < 32; i++) {
                local esc = (i >= 24)
                local r2 = sroa_escape(sink, 1.0, 2.0, esc)
                local exp2 = esc ? 13.0 : 3.0
                if (fabs(r2 - exp2) > 1e-9) throw "sroa_escape mismatch: " + r2
            }
            if (sink.len() != 8) throw "sink len mismatch"
            for (local i = 0; i < sink.len(); i++) {
                if (fabs(sink[i]._x - 11.0) > 1e-9 || fabs(sink[i]._y - 2.0) > 1e-9)
                    throw "escaped alias mutation lost"
            }

            for (local i = 0; i < 16; i++) {
                local r3 = sroa_deopt(v1, v2, 5)
                if (fabs(r3 - (12.0 + 25.0 + 6.0)) > 1e-9) throw "sroa_deopt warm mismatch: " + r3
            }
            // Trigger cold deopt with string probe!
            local r3_deopt = sroa_deopt(v1, v2, "x")
            if (fabs(r3_deopt - (12.0 + 25.0 + 100.0)) > 1e-9) throw "sroa_deopt cold mismatch: " + r3_deopt

            // Cold 2D branch inside inlined scale/add (deopts cleanly on first 2D vector!)
            local v2d_a = SroaVec(1.0, 2.0, 0.0, 2)
            local v2d_b = SroaVec(3.0, 4.0, 0.0, 2)
            local r2d = sroa_chain(v2d_a, v2d_b, false)
            if (fabs(r2d - (2.0 + 3.0 + 0.0)) > 1e-9) throw "sroa cold 2D branch mismatch: " + r2d
        )SQ")), "VInst SROA, alias identity on escape, live VInst cold deopt, and cold branch deopt");
        sq_close(v);
    }

    // Group 11: instanceof folding, polymorphic _OP_SET with virtual rhs, default-param inline in methods,
    //           _OP_COMPARITH instance field fast path, and _OP_FOREACH array fast path.
    {
        SQVM *v = sq_open(128);
        SQJitContext &ctx = sqjit_context(v->_sharedstate);
        ctx.enabled = true; ctx.precise_exits = true; ctx.threshold = 4;
        sq_pushroottable(v);
        sqstd_register_mathlib(v);
        sq_pop(v, 1);
        CHECK(run(v, _SC(R"SQ(
            // 1. instanceof folding on unboxed scalars inside constructor + deopt on real instance
            local Quat = null
            Quat = class {
                w = 1.0
                x = 0.0
                y = 0.0
                z = 0.0
                constructor(w_in = 1.0, x_in = 0.0, y_in = 0.0, z_in = 0.0) {
                    if (w_in instanceof Quat) {
                        this.w = w_in.w
                        this.x = w_in.x
                        this.y = w_in.y
                        this.z = w_in.z
                    } else {
                        this.w = w_in.tofloat()
                        this.x = x_in.tofloat()
                        this.y = y_in.tofloat()
                        this.z = z_in.tofloat()
                    }
                }
            }
            function quat_sum(a, b) {
                local q = Quat(a, b, a + b, a - b)
                return q.w + q.x + q.y + q.z
            }
            for (local i = 0; i < 32; i++) {
                local r = quat_sum(1.5, 2.5)
                if (fabs(r - 7.0) > 1e-9) throw "quat_sum mismatch: " + r
            }
            local q0 = Quat(1.0, 2.0, 3.0, 4.0)
            local q1 = Quat(q0)
            if (fabs((q1.w + q1.x + q1.y + q1.z) - 10.0) > 1e-9) throw "quat copy ctor mismatch"

            // 2. Polymorphic _OP_SET storing a virtual VInst rhs across two receiver classes
            class BoxV {
                x = 0.0
                y = 0.0
                constructor(ix = 0.0, iy = 0.0) { this.x = ix.tofloat(); this.y = iy.tofloat() }
            }
            class HolderA { v = null }
            class HolderB { pad = 0; v = null }
            function poly_set_vinst(h, x, y) {
                h.v = BoxV(x, y)
                return h.v.x + h.v.y
            }
            local ha = HolderA()
            local hb = HolderB()
            for (local i = 0; i < 40; i++) {
                local h = ((i & 1) == 0) ? ha : hb
                local s = poly_set_vinst(h, i.tofloat(), 1.5)
                if (fabs(s - (i.tofloat() + 1.5)) > 1e-9) throw "poly_set_vinst mismatch: " + s
            }
            if (ha.v == null || hb.v == null) throw "poly_set_vinst left null"

            // 3. Default-parameter inlining + free-function call inside a class method
            local function safe_div(num, den, fallback = 0.0) {
                local d = den.tofloat()
                return (d > 1e-9 || d < -1e-9) ? (num.tofloat() / d) : fallback.tofloat()
            }
            class DivUser {
                scale = 2.0
                function compute(a, b) {
                    local r1 = safe_div(a, b)
                    local r2 = safe_div(a, b, 9.0)
                    return this.scale * (r1 + r2)
                }
            }
            local du = DivUser()
            for (local i = 0; i < 32; i++) {
                local r = du.compute(10.0, 2.0)
                if (fabs(r - 20.0) > 1e-9) throw "safe_div warm mismatch: " + r
            }
            local r0 = du.compute(10.0, 0.0)
            if (fabs(r0 - 18.0) > 1e-9) throw "safe_div fallback mismatch: " + r0

            // 4. _OP_COMPARITH on instance fields + _OP_FOREACH on OT_ARRAY and table fallback
            class Acc {
                f = 0.0
                n = 0
                function step_arr(xs) {
                    foreach (x in xs) {
                        this.f += x
                        this.n += 1
                    }
                    this.f *= 1.0
                    this.f -= 0.0
                    return this.f
                }
                function div_int(d) {
                    this.n /= d
                    return this.n
                }
            }
            local acc = Acc()
            local arr = [1.0, 2.0, 3.0, 4.0]
            for (local i = 0; i < 32; i++) {
                acc.step_arr(arr)
            }
            if (fabs(acc.f - 320.0) > 1e-9 || acc.n != 128) throw "comparith/foreach array mismatch"
            // Table fallback for _OP_FOREACH
            acc.step_arr({ a = 5.0, b = 6.0 })
            if (fabs(acc.f - 331.0) > 1e-9 || acc.n != 130) throw "foreach table fallback mismatch"
            // Int /= int must preserve Squirrel integer division (130 / 4 == 32, not 32.5)
            local qint = acc.div_int(4)
            if (typeof(qint) != "integer" || qint != 32) throw "comparith int div mismatch: " + qint

            // 5. In-place VInst field reuse (must preserve external alias & weakref semantics!)
            class Vec2 {
                x = 0.0
                y = 0.0
                constructor(ix = 0.0, iy = 0.0) { this.x = ix.tofloat(); this.y = iy.tofloat() }
                function _add(o) { return Vec2(this.x + o.x, this.y + o.y) }
            }
            class Box2 { v = null; constructor() { this.v = Vec2(1.0, 2.0) } }
            function step_box(b, d) { b.v = b.v + d }
            local bx = Box2()
            local dv = Vec2(1.0, 0.5)
            for (local i = 0; i < 32; i++) step_box(bx, dv)
            if (fabs(bx.v.x - 33.0) > 1e-9 || fabs(bx.v.y - 18.0) > 1e-9) throw "inplace reuse sum mismatch"
            // Hold an external alias: next step_box MUST NOT mutate `saved`!
            local saved = bx.v
            step_box(bx, dv)
            if (fabs(saved.x - 33.0) > 1e-9 || fabs(bx.v.x - 34.0) > 1e-9) throw "inplace reuse broke alias safety!"
            // Hold a weakref: next step_box MUST NOT keep `wr` alive!
            local wr = bx.v.weakref()
            step_box(bx, dv)
            if (wr.ref() != null) throw "inplace reuse broke weakref semantics!"

            // 6. Forward-join PHI VInst SROA across if/else diamond
            function phi_vinst(cond, x, y) {
                local v = cond ? Vec2(x, y) : Vec2(0.0, 0.0)
                local w = v + Vec2(1.0, 2.0)
                return w.x + w.y
            }
            for (local i = 0; i < 32; i++) {
                local c = (i & 1) == 0
                local r = phi_vinst(c, 3.0, 4.0)
                local exp = c ? 10.0 : 3.0
                if (fabs(r - exp) > 1e-9) throw "phi_vinst mismatch: " + r
            }
        )SQ")), "instanceof folding, poly _OP_SET virtual rhs, default-param method calls, comparith, foreach, inplace reuse & PHI VInst");
        sq_close(v);
    }

    // 12. Typed SSA IR tier: short-lived table SROA + deopt materialization, nested root-call PREPCALLK replay,
    //     and refcounted field swap lifetime safety.
    {
        SQVM *v = sq_open(128);
        SQJitContext &ctx = sqjit_context(v->_sharedstate);
        ctx.enabled = true; ctx.precise_exits = true; ctx.threshold = 4;
        CHECK(run(v, _SC(R"SQ(
            class Pair {
                x = 0.0; y = 0.0
                constructor(ix, iy) { this.x = ix; this.y = iy }
                function to_pair_tbl() {
                    return { axis = Pair(this.x * 2.0, this.y * 3.0), angle = this.x + this.y }
                }
                function combine(s) {
                    local t = this.to_pair_tbl()
                    return (t.axis.x + t.axis.y) * t.angle + s
                }
            }
            local p = Pair(1.5, 2.5)
            for (local i = 0; i < 32; i++) {
                local r = p.combine(1.0)
                if (r < 42.999999 || r > 43.000001) throw "table sroa mismatch: " + r
            }
            // Trigger deopt with string concatenation while virtual table/Pair are live!
            local rs = p.combine("_ok")
            if (rs != "42_ok") throw "table sroa deopt mismatch: " + rs

            // Nested root-table call with class guard failure on inner member read:
            function root_double(v) { return v * 2.0 }
            class BaseNode {
                val = 3.0
                function eval_root() { return root_double(this.val) }
            }
            class SubNode extends BaseNode { extra = 1.0 }
            local bn = BaseNode()
            for (local i = 0; i < 32; i++) {
                local r = bn.eval_root()
                if (r < 5.999999 || r > 6.000001) throw "root prepcall warm mismatch"
            }
            local sn = SubNode()
            sn.val = 7.0
            local sr = sn.eval_root()
            if (sr < 13.999999 || sr > 14.000001) throw "root prepcall deopt replay mismatch"

            // Refcounted field swap must not free `prev` before assigning to `other`:
            class HolderArr {
                arr = null
                constructor(a) { this.arr = a }
                function swap_arr(other) {
                    local prev = this.arr
                    this.arr = other.arr
                    other.arr = prev
                    return this.arr[0] + other.arr[0]
                }
            }
            local ha = HolderArr([10, 20])
            local hb = HolderArr([30, 40])
            for (local i = 0; i < 32; i++) {
                if (ha.swap_arr(hb) != 40) throw "swap_arr mismatch"
            }
        )SQ")), "typed SSA IR table SROA + deopt, nested root PREPCALLK replay, and field swap refcount safety");
        sq_close(v);
    }

    // 13. Typed SSA IR tier: OT_CLASS static member reads (IR_CLASS_GETK), root-table float constants,
    //     and builtin assert(cond [, msg]) fast path + false deopt throwing exact error message.
    {
        SQVM *v = sq_open(128);
        SQJitContext &ctx = sqjit_context(v->_sharedstate);
        ctx.enabled = true; ctx.precise_exits = true; ctx.threshold = 4;
        CHECK(run(v, _SC(R"SQ(
            ROOT_TAU <- 6.283185307179586
            class PhysConst {
                static RADIUS = 6378137.0
                static SCALE = 2.0
            }
            class GeoCalc {
                factor = 0.5
                function compute(x) {
                    assert(x > 0.0, "x must be positive")
                    assert(this.factor > 0.0)
                    return (x * PhysConst.SCALE + ROOT_TAU) / PhysConst.RADIUS * this.factor
                }
            }
            local g = GeoCalc()
            local expected = (10.0 * 2.0 + 6.283185307179586) / 6378137.0 * 0.5
            for (local i = 0; i < 32; i++) {
                local r = g.compute(10.0)
                local d = r - expected
                if (d < 0) d = -d
                if (d > 1e-12) throw "class/root/assert fast path mismatch: " + r
            }
            // Verify assert(false, msg) deopts and throws exact message:
            local caught = null
            try {
                g.compute(-1.0)
            } catch (e) {
                caught = e
            }
            if (caught != "x must be positive") throw "assert false deopt mismatch: " + caught
        )SQ")), "typed SSA IR static class read, root float constant, and assert fast path + deopt");
        sq_close(v);
    }

    // 14. Typed SSA IR tier: IR_CALL_DIRECT return-value lifetime across subsequent direct calls,
    //     returned-table _OP_GETK, and same-target polymorphic method dispatch across subclasses.
    {
        SQVM *v = sq_open(128);
        SQJitContext &ctx = sqjit_context(v->_sharedstate);
        ctx.enabled = true; ctx.precise_exits = true; ctx.threshold = 4;
        CHECK(run(v, _SC(R"SQ(
            class Box2 {
                a = 0.0; b = 0.0
                constructor(ia, ib) { this.a = ia; this.b = ib }
            }
            // Big enough to avoid inlining (>65 insns) so callers use IR_CALL_DIRECT:
            function make_pair_heavy(x) {
                local s = x
                for (local i = 0; i < 4; i++) {
                    s = s + 0.25
                    s = s * 1.0
                    s = s + 0.0
                    s = s - 0.0
                    s = s * 1.0
                    s = s + 0.0
                    s = s - 0.0
                    s = s * 1.0
                }
                return { first = Box2(s, s + 1.0), second = Box2(s + 2.0, s + 3.0) }
            }
            function combine_two_calls(x) {
                local t1 = make_pair_heavy(x)
                local t2 = make_pair_heavy(x + 10.0)
                return t1.first.a + t1.second.b + t2.first.a + t2.second.b
            }
            for (local i = 0; i < 32; i++) {
                local r = combine_two_calls(1.0)
                // t1: s=2 -> first.a=2, second.b=5; t2: s=12 -> first.a=12, second.b=15 => sum=34
                if (r < 33.999999 || r > 34.000001) throw "direct call lifetime mismatch: " + r
            }

            // Same-target polymorphic inherited method across SubA / SubB, plus override in SubC:
            class PolyBase {
                v = 0.0
                constructor(iv) { this.v = iv }
                function helper() { return this.v * 2.0 }
                function run_poly() { return this.helper() + 1.0 }
            }
            class PolySubA extends PolyBase { a = 1 }
            class PolySubB extends PolyBase { b = 2 }
            class PolySubC extends PolyBase {
                function helper() { return this.v * 10.0 }
            }
            local sa = PolySubA(3.0)
            local sb = PolySubB(4.0)
            for (local i = 0; i < 32; i++) {
                local obj = (i % 2 == 0) ? sa : sb
                local r = obj.run_poly()
                local exp = (i % 2 == 0) ? 7.0 : 9.0
                if (r < exp - 1e-6 || r > exp + 1e-6) throw "poly inherited method mismatch: " + r
            }
            // SubC overrides helper() -> must deopt and return 51.0 (not 11.0)!
            local sc = PolySubC(5.0)
            local rc = sc.run_poly()
            if (rc < 50.999999 || rc > 51.000001) throw "poly override deopt mismatch: " + rc
        )SQ")), "typed SSA IR direct-call return lifetime, table GETK, and same-target polymorphic dispatch");
        sq_close(v);
    }

    // 15. Typed SSA IR tier: loop-carried virtual instance SROA (accumulator Vec across for/foreach loop)
    //     + cold deopt inside the loop materializing the live virtual accumulator accurately.
    {
        SQVM *v = sq_open(128);
        SQJitContext &ctx = sqjit_context(v->_sharedstate);
        ctx.enabled = true; ctx.precise_exits = true; ctx.threshold = 4;
        CHECK(run(v, _SC(R"SQ(
            class AccVec {
                x = 0.0; y = 0.0; z = 0.0
                constructor(ix = 0.0, iy = 0.0, iz = 0.0) {
                    this.x = ix.tofloat(); this.y = iy.tofloat(); this.z = iz.tofloat()
                }
                function add(o) { return AccVec(this.x + o.x, this.y + o.y, this.z + o.z) }
            }
            function sum_vecs(arr, scale) {
                local acc = AccVec(0.0, 0.0, 0.0)
                foreach (v in arr) {
                    acc = acc.add(v)
                }
                return (acc.x + acc.y + acc.z) * scale
            }
            local arr = [AccVec(1.0, 2.0, 3.0), AccVec(4.0, 5.0, 6.0), AccVec(7.0, 8.0, 9.0)]
            for (local i = 0; i < 32; i++) {
                local r = sum_vecs(arr, 2.0)
                // sum = 45.0 * 2.0 = 90.0
                if (r < 89.999999 || r > 90.000001) throw "loop sroa warm mismatch: " + r
            }
            // Trigger deopt after loop while `acc` is live, by passing a string scale? No, test deopt
            // inside loop by passing an object of a different class at the end of arr!
            class OtherVec { x = 10.0; y = 20.0; z = 30.0 }
            local arr2 = [AccVec(1.0, 2.0, 3.0), OtherVec()]
            local r2 = sum_vecs(arr2, 1.0)
            // sum = (1+10)+(2+20)+(3+30) = 66.0
            if (r2 < 65.999999 || r2 > 66.000001) throw "loop sroa deopt mismatch: " + r2
        )SQ")), "typed SSA IR loop-carried virtual instance SROA + mid-loop deopt materialization");
#ifndef NO_GARBAGE_COLLECTOR
        // The script returned a scalar and retained no instance. Inspect before GC or VM teardown.
        SQInteger live_instances = 0;
        for(auto *object = v->_sharedstate->_gc_chain; object; object = object->_next) {
            if(object->GetType() == OT_INSTANCE) ++live_instances;
        }
        CHECK(live_instances == 0, "loop temporaries released every materialized instance");
#endif
        sq_close(v);
    }

    if(failures == 0) {
        fprintf(stdout, "[OK] general-purpose speculative LLVM JIT tier tests (15 groups)\n");
    }
    return failures ? 1 : 0;
}
