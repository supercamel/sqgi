#include "sqpcheader.h"
#include "sqvm.h"
#include "sqtable.h"
#include "sqclass.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqstring.h"
#include "sqstdmath.h"
#include "jit/sqjit.h"
#include "jit/sqjit_context.h"
#include "jit/sqjit_diagnostics.h"
#include "jit/sqjit_feedback.h"
#include "jit/sqjit_observe.h"
#include <atomic>
#include <cstdio>
#include <limits>
#include <thread>

static bool check(bool ok, const char *message)
{
    if(!ok) std::fprintf(stderr, "FAIL: %s\n", message);
    return ok;
}

static bool run(SQVM *v, const SQChar *source)
{
    SQInteger top = sq_gettop(v);
    bool ok = SQ_SUCCEEDED(sq_compilebuffer(v, source, scstrlen(source), _SC("llvm-regressions"), SQTrue));
    if(ok) {
        sq_pushroottable(v);
        ok = SQ_SUCCEEDED(sq_call(v, 1, SQFalse, SQFalse));
    }
    if(!ok) {
        sq_getlasterror(v);
        const SQChar *message = nullptr;
        if(SQ_SUCCEEDED(sq_getstring(v, -1, &message))) scprintf(_SC("script failed: %s\n"), message);
    }
    sq_settop(v, top);
    return ok;
}

static SQObjectPtr lookup(SQVM *v, const SQChar *name)
{
    SQObjectPtr object;
    _table(v->_roottable)->Get(SQObjectPtr(SQString::Create(v->_sharedstate, name)), object);
    return object;
}

static SQFunctionProto *proto(SQVM *v, const SQChar *name)
{
    auto object = lookup(v, name);
    return sq_type(object) == OT_CLOSURE ? _closure(object)->_function : nullptr;
}

static bool ran_tier(SQVM *v, const SQChar *name, SQJitGeneralTier tier)
{
    auto *p = proto(v, name);
    SQJitObservation obs{};
    return check(p && p->_jit && p->_jit->_entry && p->_jit->_entry->_general_tier == tier &&
                 sqjit_observe_proto(p, obs) && obs.frame.successes + obs.direct.successes > 0, name);
}

// Statistics force the C++ call helper, so inspect the generated call
// path with an entry probe instead. Each worker owns a separate VM.
static thread_local SQJitDirectFn saved_entry;
static thread_local unsigned direct_entries;
static thread_local bool valid_frame;

static SQInteger inspect_frame(SQVM *v, SQClosure *clo, SQInteger base, SQObjectPtr *result)
{
    ++direct_entries;
    valid_frame &= base == v->_stackbase && v->Registers() == v->_stack._vals + base;
    if(direct_entries == 1) {
        // The caller must rebuild its register pointer after this move.
        valid_frame &= SQ_SUCCEEDED(sq_reservestack(v, 8192));
        valid_frame &= v->Registers() == v->_stack._vals + base;
    }
    return saved_entry(v, clo, base, result);
}

static bool nested_frames(SQVM *v, SQJitGeneralTier tier)
{
    auto &ctx = sqjit_context(v->_sharedstate);
    sq_pushroottable(v);
    sq_pushstring(v, _SC("frame_api"), -1);
    sq_newtable(v);
    sq_pushstring(v, _SC("text"), -1);
    sq_newclosure(v, [](SQVM *vm) -> SQInteger {
        sq_pushstring(vm, _SC("hello"), -1);
        return 1;
    }, 0);
    if(SQ_FAILED(sq_newslot(v, -3, SQFalse)) || SQ_FAILED(sq_newslot(v, -3, SQFalse))) return false;
    sq_pop(v, 1);
    if(!run(v, _SC(R"SQ(
        class Frame {
            // The array literal keeps the callee out of the SSA inliner.
            function child(a, n) {
                local s = a.text("hello", -1)
                local pair = [n, s.len()]
                return pair[0] + pair[1]
            }
        }
        frame <- Frame()
        frame_child <- Frame.child
        function frame_caller(f, a, n) {
            local y = f.child(a, n)
            return y + 7
        }
        for(local i=0; i<80; ++i) {
            if(frame.child(frame_api, i) != i+5 || frame_caller(frame, frame_api, i) != i+12)
                throw "bad nested result"
        }
    )SQ"))) return false;
    auto *child = proto(v, _SC("frame_child"));
    auto *caller = proto(v, _SC("frame_caller"));
    if(!check(child && child->_jit && child->_jit->_entry && child->_jit->_entry->_direct_entry &&
              caller && caller->_jit && caller->_jit->_entry && caller->_jit->_entry->_general_tier == tier,
              "nested calls must compile")) return false;
    auto *native = child->_jit->_entry;
    saved_entry = (SQJitDirectFn)native->_direct_entry;
    direct_entries = 0;
    valid_frame = true;
    native->_direct_entry = (void *)inspect_frame;
    const bool stats = ctx.collect_stats;
    ctx.collect_stats = false;
    bool ok = run(v, _SC("for(local i=0; i<32; ++i) if(frame_caller(frame, frame_api, i) != i+12) throw \"bad frame\""));
    ctx.collect_stats = stats;
    native->_direct_entry = (void *)saved_entry;
    return ok && check(direct_entries == 32 && valid_frame, "nested LLVM calls must update the active registers");
}

// Each call appends exactly once, including after an inlined side exit.
static bool specialized_append(SQVM *v)
{
    if(!run(v, _SC(R"SQ(
        class Buffer {
            pairs = null
            constructor() { pairs = [] }
            function add(a, b) { pairs.append([a,b]); return this }
        }
        function insert_pair(b, i) {
            b.add(i, i+1)
            return i+2
        }
        append_pair <- Buffer.add
        local b=Buffer()
        for(local i=0; i<32; ++i) b.add(i, i+1)
        for(local i=0; i<96; ++i) if(insert_pair(b, i)!=i+2) throw "bad result"
        if(b.pairs.len()!=128) throw "replayed append"
        for(local i=0; i<96; ++i)
            if(b.pairs[i+32][0]!=i || b.pairs[i+32][1]!=i+1) throw "bad pair"
    )SQ"))) return false;
    auto *append = proto(v, _SC("append_pair"));
    auto *caller = proto(v, _SC("insert_pair"));
    SQJitObservation obs{};
    return check(append && append->_jit && append->_jit->_entry &&
                 append->_jit->_entry->_native_kind == SQ_JIT_NATIVE_APPEND_LITERAL &&
                 caller && sqjit_observe_proto(caller, obs) && obs.compile_attempts == 1 &&
                 obs.frame.successes + obs.frame.side_exits > 0,
                 "avoid redundant compilation after an inlined append");
}

// Check that inlining respects a compiled byte scan, including changes
// to the lookup table captured by the closure.
static bool specialized_scan(SQVM *v)
{
    if(!run(v, _SC(R"SQ(
        local allowed = array(127, true)
        token <- function(s) {
            foreach (c in s) if (c < 33 || c > 126 || !allowed[c]) return false
            return true
        }
        function scan_caller(s) {
            local accepted = token(s)
            return accepted ? 1 : 0
        }
        for(local i=0; i<32; ++i) if(!token("book")) throw "warmup"
        for(local i=0; i<96; ++i) {
            allowed[98] = (i%2 == 0)
            if(scan_caller("book") != 1-i%2) throw "stale byte scan"
        }
    )SQ"))) return false;
    auto *scan = proto(v, _SC("token"));
    auto *caller = proto(v, _SC("scan_caller"));
    SQJitObservation obs{};
    return check(scan && scan->_jit && scan->_jit->_entry &&
                 scan->_jit->_entry->_native_kind == SQ_JIT_NATIVE_BYTE_SCAN &&
                 caller && sqjit_observe_proto(caller, obs) && obs.compile_attempts == 1 &&
                 obs.frame.successes + obs.frame.side_exits > 0,
                 "avoid redundant compilation after an inlined scan");
}

static bool constructor_exit(SQVM *v, SQJitGeneralTier tier)
{
    // Compile the caller on the second trip while the constructor still
    // needs feedback. Resuming it cannot supply a result on return because
    // constructors discard their return value.
    auto &ctx = sqjit_context(v->_sharedstate);
    const auto threshold = ctx.threshold;
    ctx.threshold = 2;
    bool ok = run(v, _SC(R"SQ(
        class Ticket {
            value = 0
            constructor(x) { this.value = x + 1 }
        }
        class TicketCounter {
            last = null
            count = 0
            function issue(i) {
                local ticket = Ticket(i)
                this.last = ticket
                this.count += 1
                return ticket
            }
        }
        local counter = TicketCounter()
        issue <- TicketCounter.issue
        for (local i = 0; i < 3; ++i) {
            local t = counter.issue(i)
            if (t == null || t != counter.last || t.value != i + 1 || counter.count != i + 1)
                throw "lost constructor result or repeated caller write"
        }
    )SQ"));
    ctx.threshold = threshold;
    if(!ok) return false;
    if(tier == SQ_JIT_GENERAL_DIRECT) return ran_tier(v, _SC("issue"), tier);
    auto *p = proto(v, _SC("issue"));
    auto *stats = p ? sqjit_diag_get_proto(p) : nullptr;
    return check(p && p->_jit && p->_jit->_entry && p->_jit->_entry->_general_tier == tier &&
                 stats && stats->exec_side_exits > 0, "SSA constructor side exit");
}

static bool numeric(SQVM *v, SQJitGeneralTier tier)
{
    if(!run(v, _SC(R"SQ(
        class Meter { writes = 0; low = ::min; high = ::max; limit = ::clamp }
        m <- Meter()
        function branch(m, x) { m.writes = 3; if(x) m.writes = 7; return m.writes }
        function computed(m, x) { m.writes = 3; if(x * 2.0) m.writes = 7; return m.writes }
        function logic(m, x) {
            m.writes = 0
            x && (m.writes = m.writes + 1)
            x || (m.writes = m.writes + 2)
            if (!x) m.writes = m.writes + 4
            return m.writes
        }
        function order_flags(m, x, y) {
            m.writes = 0
            if (x > y) m.writes = 1
            if (x >= y) m.writes = m.writes + 2
            if (x < y) m.writes = m.writes + 4
            if (x <= y) m.writes = m.writes + 8
            return m.writes
        }
        function mixed_flags(m, x) {
            m.writes = x > 0 ? 1 : 0
            return m.writes + (x <= 0 ? 2 : 0)
        }
        // The field store forces the general compiler. Capture the first
        // result below the compilation threshold as a host-specific oracle.
        function constant_nan(m) { m.writes = 15; local z = 0.0; return z / z }
        cold_nan <- constant_nan(m)
        hot_nan <- null
        function divide(m, x, y) { m.writes = 1 + m.writes; return x / y }
        function smaller(m, x, y) { m.writes = 11; return m.low(x, y) }
        function larger(m, x, y) { m.writes = 12; return m.high(x, y) }
        function bounded(m, x, lo, hi) { m.writes = 13; return m.limit(x, lo, hi) }
        function inverted(m) { m.writes = 14; return m.limit(3, 8, 2) }
        function remainder(m, x, y) { m.writes = 1 + m.writes; return x % y }
        for(local i=0; i<20; i++) {
            local x = (i % 2) ? 2.0 : 0.0
            hot_nan = constant_nan(m)
            order_flags(m, x, 1.0); mixed_flags(m, x)
            smaller(m, x, 1.0); larger(m, x, 1.0)
            bounded(m, x, -1.0, 1.0); inverted(m)
            branch(m, x); computed(m, x); logic(m, x); divide(m, 16, -2); remainder(m, -17, 2)
        }
    )SQ"))) return false;
    bool ok = true;
    for(auto name : {_SC("branch"), _SC("computed"), _SC("logic"), _SC("divide"), _SC("remainder"),
                     _SC("order_flags"), _SC("mixed_flags"), _SC("smaller"), _SC("larger"),
                     _SC("bounded"), _SC("inverted"), _SC("constant_nan")})
        ok &= ran_tier(v, name, tier);
    auto cold = lookup(v, _SC("cold_nan")), hot = lookup(v, _SC("hot_nan"));
    ok &= check(sq_type(cold) == OT_FLOAT && sq_type(hot) == OT_FLOAT &&
                _float(cold) != _float(cold) && _rawval(cold) == _rawval(hot),
                "constant division preserves the interpreter's NaN bits");
    if(!ok) return false;
    auto *div_stats = sqjit_diag_get_proto(proto(v, _SC("divide")));
    auto *rem_stats = sqjit_diag_get_proto(proto(v, _SC("remainder")));
    const SQInteger div_exits = div_stats->exec_side_exits, rem_exits = rem_stats->exec_side_exits;
    ok = run(v, _SC(R"SQ(
        // ObjCmp treats identical float bits as equal. A mixed pair
        // compares numerically, so either sign of zero equals integer 0.
        local z = 0.0, nan = z / z
        if (bounded(m, 3.0, 8.0, 2.0) != 8.0 || bounded(m, 9.0, 8.0, 2.0) != 2.0 ||
            !isnan(bounded(m, z, nan, 1.0)) || !isnan(bounded(m, z, -1.0, nan)) ||
            !isnan(bounded(m, nan, -1.0, 1.0))) throw "clamp ordering or NaN"
        if (inverted(m) != 8 || typeof inverted(m) != "integer") throw "integer clamp"
        foreach (pick in [smaller, larger]) {
            if (1.0 / pick(m, z, -z) < 0.0 || 1.0 / pick(m, -z, z) > 0.0)
                throw "min/max must preserve first zero"
            if (!isnan(pick(m, nan, z)) || !isnan(pick(m, z, nan)))
                throw "min/max must propagate NaN in either argument"
        }
        local wide = 9007199254740993
        if (smaller(m, wide, wide+1) != wide || larger(m, wide-1, wide) != wide ||
            bounded(m, wide, wide-1, wide+1) != wide || typeof smaller(m, 0, 1) != "integer" ||
            typeof larger(m, 0, 1) != "integer" || typeof bounded(m, 2, 0, 4) != "integer")
            throw "integer arguments after float warmup"
        if (order_flags(m, z, nan) != 3 || order_flags(m, nan, nan) != 10 ||
            order_flags(m, nan, -nan) != 3 || order_flags(m, z, -z) != 3 ||
            order_flags(m, -z, z) != 3 || order_flags(m, -1.0, z) != 12)
            throw "same-tag float ordering"
        if (mixed_flags(m, -z) != 2 || mixed_flags(m, nan) != 1)
            throw "mixed numeric ordering"
        foreach (x in [0.0 / 0.0, -2.5, 0.0, -0.0]) {
            local zero = x == 0.0
            if(branch(m,x) != (zero ? 3 : 7)) throw "float branch"
            if(computed(m,x) != (zero ? 3 : 7)) throw "unboxed float branch"
            if(logic(m,x) != (zero ? 6 : 1)) throw "float short circuit"
        }
        local min = -9223372036854775807 - 1
        m.writes = 0
        local err = null
        try { divide(m, min, -1) } catch(e) { err = e }
        if(err != "integer overflow" || m.writes != 1) throw "overflow or replayed division"
        if(remainder(m,min,-1) != 0 || m.writes != 2) throw "overflow or replayed remainder"
        if(divide(m,min,1) != min || remainder(m,-17,2) != -1 || m.writes != 4) throw "signed arithmetic"
        try { divide(m,1,0) } catch(e) { err = e }
        if(err != "division by zero" || m.writes != 5) throw "zero divisor"
        try { remainder(m,1,0) } catch(e) { err = e }
        if(err != "modulo by zero" || m.writes != 6) throw "zero modulus"
    )SQ"));
    return ok && check(div_stats->exec_side_exits == div_exits + 2 &&
                       rem_stats->exec_side_exits == rem_exits + 2,
                       "native arithmetic guards resumed both exceptional pairs");
}

static bool loop_carried_objects(SQVM *v, SQJitGeneralTier tier)
{
    // Re-executing a constructor must not drop the loop's previous value.
    // The first loop merges a field with a new instance. The second carries
    // two freshly allocated instances and returns one to its caller.
    if(!run(v, _SC(R"SQ(
        class Token {
            value = 0.0
            constructor(x) { this.value = x }
        }
        class Window {
            start = null
            constructor() { this.start = Token(-4.0) }
            function rolling(x, stop) {
                local prev = this.start, total = 0.0
                for(local k = 1; k <= 8; ++k) {
                    local next = Token(x + k)
                    if(k == stop) return prev.value + next.value
                    total += 2.0 * prev.value + next.value
                    prev = next
                }
                return total
            }
            function rotate(x) {
                local a = Token(x), b = Token(x + 1.0)
                for(local k = 1; k <= 6; ++k) {
                    local c = Token(x + k)
                    c.value += a.value + b.value
                    a = b
                    b = c
                }
                return a
            }
        }
        window <- Window()
        rolling <- Window.rolling
        rotate <- Window.rotate
        for(local i = 0; i < 32; ++i) {
            local x = i * 0.25
            if(window.rolling(x, 0) != 84.0 + 22.0 * x) throw "lost previous iteration"
            if(window.rotate(x).value != 34.0 + 25.0 * x) throw "lost rotating instance"
        }
    )SQ"))) return false;
    if(!ran_tier(v, _SC("rolling"), tier) || !ran_tier(v, _SC("rotate"), tier)) return false;
    auto *stats = sqjit_diag_get_proto(proto(v, _SC("rolling")));
    const SQInteger before = stats->exec_side_exits;
    if(!run(v, _SC("if(window.rolling(2.0, 5) != 13.0) throw \"lost instance on side exit\""))) return false;
    return tier != SQ_JIT_GENERAL_SSA ||
           check(stats->exec_side_exits == before + 1, "cold branch resumed with both instances");
}

static bool classes(SQVM *v)
{
    if(!run(v, _SC(R"SQ(
        class Base { field = 17 }
        function plain() { return class {} }
        function derived() { return class extends Base {} }
        function annotated() { return class </ flag = 9 /> {} }
        function annotated_derived() { return class extends Base </ flag = 9 /> {} }
        for(local i=0; i<12; i++) {
            if(plain().getbase() != null || derived()().field != 17) throw "class base"
            if(annotated().getattributes(null).flag != 9) throw "missing class attributes"
            local c = annotated_derived()
            if(c.getattributes(null).flag != 9 || c().field != 17) throw "derived class attributes"
        }
        class Empty {}
    )SQ"))) return false;
    bool ok = true;
    for(auto name : {_SC("plain"), _SC("derived"), _SC("annotated"), _SC("annotated_derived")})
        ok &= ran_tier(v, name, SQ_JIT_GENERAL_DIRECT);
    for(auto name : {_SC("Empty"), _SC("Base")}) {
        auto type = lookup(v, name);
        SQClass *cls = _class(type);
        SQInstance *first = cls->CreateInstance();
        SQObjectPtr owner(first);
        if(cls->_defaultvalues.size()) first->_values[0] = SQInteger(41);
        owner.Null();
        owner = cls->CreateInstance();
        ok &= check(_instance(owner) == first, "exercise recycled instance");
        if(cls->_defaultvalues.size()) ok &= check(_integer(first->_values[0]) == 17, "restore field default");
    }
    return ok;
}

static bool warmup(SQVM *v)
{
    auto &ctx = sqjit_context(v->_sharedstate);
    const SQInteger max = std::numeric_limits<SQInteger>::max();
    bool ok = true;
    std::unique_ptr<SQJitFeedback> oversized(SQJitFeedback::TryCreate(1, max));
    ok &= check(!oversized, "unallocatable feedback fails without throwing");
    for(SQInteger scale : {1, 4, 8, 32}) {
        ctx.threshold = max / scale;
        ok &= check(ctx.ScaledThreshold(scale) == ctx.threshold * scale, "last exact threshold");
        if(scale > 1) {
            ++ctx.threshold;
            ok &= check(ctx.ScaledThreshold(scale) == max, "first saturated threshold");
        }
        ctx.threshold = max;
        ok &= check(ctx.ScaledThreshold(scale) == max, "maximum threshold");
    }
    ctx.threshold = 100;
    if(!run(v, _SC(R"SQ(
        function sum(a,n) { local s=0; for(local i=0;i<n;i++) s+=a[0]; return s }
        if(sum([3],70) != 210) throw "warm loop"
    )SQ"))) return false;
    auto *p = proto(v, _SC("sum"));
    if(!check(p && p->_jit && p->_jit->_loop_regions.size() == 1, "cached eligible loop")) return false;
    auto *stats = sqjit_diag_get_loop(p, p->_jit->_loop_regions[0].header);
    if(!check(stats && stats->region_searches == 1 && stats->compile_attempts == 0, "one search during warmup"))
        return false;
    if(!run(v, _SC("if(sum([3],70) != 210) throw \"native loop\""))) return false;
    ok &= check(stats->region_searches == 1 && stats->exec_successes > 0, "cached loop reaches native execution");

    ctx.threshold = 8;
    if(!run(v, _SC("function add(x) { return x+3 }; add(2)"))) return false;
    auto *add = proto(v, _SC("add"));
    if(!check(add && add->_jit && add->_jit->_feedback, "arithmetic feedback collected")) return false;
    bool saw_int = false;
    for(auto &site : add->_jit->_feedback->sites) {
        ok &= check(!site.shapes && !site.calls, "arithmetic feedback allocates no member or call records");
        saw_int |= site.lhs_types == SQ_FB_INT && site.rhs_types == SQ_FB_INT;
    }
    return check(saw_int, "integer arithmetic sampled") && ok;
}

int main(int argc, char **)
{
    auto tier = argc == 2 ? SQ_JIT_GENERAL_DIRECT : SQ_JIT_GENERAL_SSA;
    // Independent VMs compile concurrently, then retire their ORC modules at close.
    std::atomic<int> ready{0};
    auto worker = [&](bool &ok) {
        SQVM *v = sq_open(128);
        sq_pushroottable(v);
        sqstd_register_mathlib(v);
        sq_pop(v, 1);
        auto &ctx = sqjit_context(v->_sharedstate);
        ctx.enabled = ctx.precise_exits = true;
        ctx.threshold = 4;
        sqjit_observe_enable(v);
        ++ready;
        while(ready.load() < 2) std::this_thread::yield();
        ok = numeric(v, tier);
        ok = constructor_exit(v, tier) && ok;
        ok = loop_carried_objects(v, tier) && ok;
        ok = classes(v) && ok;
        ok = nested_frames(v, tier) && ok;
        ok = specialized_scan(v) && ok;
        ok = specialized_append(v) && ok;
        ok = warmup(v) && ok;
        sq_close(v);
    };
    bool a = false, b = false;
    std::thread other(worker, std::ref(a));
    worker(b);
    other.join();
    return a && b ? 0 : 1;
}
