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
            CHECK(fp && fp->_jit && fp->_jit->_entry && fp->_jit->_entry->_is_general_tier &&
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

    if(failures == 0) {
        fprintf(stdout, "[OK] general-purpose speculative LLVM JIT tier tests (7 groups)\n");
    }
    return failures ? 1 : 0;
}
