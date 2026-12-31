#include "sqpcheader.h"
#include "sqvm.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqtable.h"
#include "sqstring.h"
#include "jit/sqjit_intrinsics.h"
#include <vector>
#include "sqstdmath.h"
#include "jit/sqjit_context.h"
#include "jit/sqjit.h"
#include "jit/sqjit_observe.h"
#include "jit/sqjit_platform.h"
#include <stdio.h>
#include <initializer_list>
#include <limits>
#include <string>
#include <cmath>
#include <cstring>
#if SQJIT_HAS_X64_NATIVE
#include <xmmintrin.h>
#endif

#define CHECK(c, msg) do { if(!(c)) { fprintf(stderr, "FAIL: %s\n", msg); ++rc; } } while(0)
static SQInteger fake_sqrt(HSQUIRRELVM v) { sq_pushfloat(v, 123.0f); return 1; }
static bool run(SQVM *v, const SQChar *source)
{
    SQInteger top = sq_gettop(v);
    bool ok = SQ_SUCCEEDED(sq_compilebuffer(v, source, scstrlen(source), _SC("intrinsics"), SQTrue));
    if(ok) { sq_pushroottable(v); ok = SQ_SUCCEEDED(sq_call(v, 1, SQFalse, SQTrue)); }
    if(!ok) {
        sq_getlasterror(v); const SQChar *message = NULL;
        if(SQ_SUCCEEDED(sq_getstring(v, -1, &message))) scprintf(_SC("FAIL: %s\n"), message);
    }
    sq_settop(v, top); return ok;
}
static SQJitObservation observe(SQVM *v, const SQChar *name)
{
    SQJitObservation o = {};
    sq_pushroottable(v); sq_pushstring(v, name, -1);
    if(SQ_SUCCEEDED(sq_get(v, -2))) {
        HSQOBJECT value; sq_getstackobj(v, -1, &value);
        if(sq_type(value) == OT_CLOSURE) sqjit_observe_proto(_closure(value)->_function, o);
        sq_pop(v, 1);
    }
    sq_pop(v, 1); return o;
}
static bool call_numeric(SQVM *v, const SQChar *name, SQFloat first, SQFloat second,
    SQFloat &out, const SQInteger *integer = NULL)
{
    SQInteger top = sq_gettop(v);
    sq_pushroottable(v); sq_pushstring(v, name, -1);
    bool ok = SQ_SUCCEEDED(sq_get(v, -2));
    if(ok) {
        sq_pushroottable(v);
        if(integer) sq_pushinteger(v, *integer); else sq_pushfloat(v, first);
        sq_pushfloat(v, second);
        ok = SQ_SUCCEEDED(sq_call(v, 3, SQTrue, SQTrue)) && sq_gettype(v, -1) == OT_FLOAT &&
            SQ_SUCCEEDED(sq_getfloat(v, -1, &out));
    }
    sq_settop(v, top);
    return ok;
}

static int rounding_loop_contracts()
{
    int rc = 0;
#if SQJIT_HAS_EXTERNAL_NATIVE
    SQVM *v = sq_open(128);
    sq_pushroottable(v); sqstd_register_mathlib(v); sq_pop(v, 1);
    auto &ctx = sqjit_context(v->_sharedstate);
    ctx.enabled = true;
    ctx.threshold = 1;
    sqjit_observe_enable(v);
    CHECK(run(v, _SC(
        "function downward(x,y) { local r=y; for(local i=0;i<3;i++) r=floor(x); return r }\n"
        "function upward(x,y) { local r=y; for(local i=0;i<3;i++) r=ceil(x); return r }\n"
    )), "compile rounding loops");
    const SQFloat inf = std::numeric_limits<SQFloat>::infinity();
    const SQFloat inputs[] = {0.0, -0.0, 0.125, -0.125, 7.0, -2.5, 4503599627370495.5,
                              std::numeric_limits<SQFloat>::denorm_min(), -inf, inf,
                              std::numeric_limits<SQFloat>::quiet_NaN()};
    for(bool down : {true,false}) {
        auto name = down ? _SC("downward") : _SC("upward");
        for(auto x : inputs) {
            SQFloat actual = 0, expected = down ? std::floor(x) : std::ceil(x);
            CHECK(call_numeric(v,name,x,5,actual), "rounding result is a float");
            CHECK((std::isnan(expected) && std::isnan(actual)) ||
                  !std::memcmp(&actual,&expected,sizeof(expected)), "direction and signed zero");
        }
        CHECK(observe(v,name).frame.successes > 0, "rounding executes as a native frame");
    }
    const auto before = observe(v,_SC("downward")).frame.guard_failures;
    CHECK(run(v, _SC("floor = ceil")), "replace guarded rounding function");
    SQFloat actual = 0;
    CHECK(call_numeric(v,_SC("downward"),-2.125,0,actual) && actual == -2,
          "rebound floor executes the replacement");
    CHECK(observe(v,_SC("downward")).frame.guard_failures > before, "rebind invalidates the frame");
    sq_close(v);
#endif
    return rc;
}

static int native_closure_lifetime_contracts()
{
    int rc = 0;
#if SQJIT_HAS_EXTERNAL_NATIVE
    SQVM *v = sq_open(64);
    sq_pushroottable(v); sqstd_register_mathlib(v); sq_pop(v, 1);
    SQJitContext &ctx = sqjit_context(v->_sharedstate);
    ctx.enabled = true; ctx.threshold = 1; ctx.trace = ctx.trace_stats = false;
    sqjit_observe_enable(v);
    {
        SQObjectPtr key(SQString::Create(v->_sharedstate, _SC("sqrt"))), original;
        CHECK(_table(v->_roottable)->Get(key, original), "obtain original math closure");
        SQObjectPtr clone(_nativeclosure(original)->Clone());
        SQNativeClosure *old_address = _nativeclosure(clone);
        SQObjectPtr witness(old_address->GetWeakRef(OT_NATIVECLOSURE));
        CHECK(_table(v->_roottable)->Set(key, clone), "install independently owned math closure");
        CHECK(run(v, _SC(
            "function marker(x) { return x } "
            "function native_lifetime(n) { marker(0); local sum=0.0; "
            "for(local i=0;i<n;i++) sum+=sqrt(4.0); return marker(sum); } "
            "for(local j=0;j<3;j++) if(native_lifetime(37)!=74.0) throw \"math lifetime warmup\";"
        )), "warm native math lifetime fixture");
        SQJitObservation before = observe(v, _SC("native_lifetime"));
        CHECK(before.loop.successes > 0, "native closure lifetime fixture executes compiled loop");
        SQObjectPtr fixture;
        _table(v->_roottable)->Get(SQObjectPtr(SQString::Create(v->_sharedstate,_SC("native_lifetime"))),fixture);
        SQJitProto *jit = _closure(fixture)->_function->_jit;
        bool entry_check = false;
        if(jit && jit->_first_loop.code.Entry()) {
            const uint32_t *words=(const uint32_t *)jit->_first_loop.code.Entry();
            SQInteger end=0,last_return=-1;
            for(SQInteger i=0;i<jit->_first_loop.code.MappedSize()/4;++i) {
                if(words[i]) end=i+1;
                if(words[i]==0xd65f03c0u) last_return=i;
            }
            entry_check=last_return>=0 && end>last_return+1 &&
                (words[end-1]&0xfc000000u)==0x14000000u;
        }
        CHECK(entry_check,"native closure address-reuse fixture exercises hoisted entry guard");
        SQObjectPtr replacement(_nativeclosure(original)->Clone());
        _nativeclosure(replacement)->_function = fake_sqrt;
        // Clone also copies the optional fast entry for the original sqrt.
        _nativeclosure(replacement)->_leaf = NULL;
        _nativeclosure(replacement)->_leaf_context = NULL;
        clone.Null(); v->temp_reg.Null();
        CHECK(_table(v->_roottable)->Set(key, replacement), "release guarded native closure");
        CHECK(sq_type(_weakref(witness)->_obj) == OT_NULL,
            "generated code does not keep native closure alive");
        std::vector<SQObjectPtr> copies; copies.reserve(64);
        bool reused = false;
        for(int i=0;i<64;++i) {
            copies.push_back(SQObjectPtr(_nativeclosure(replacement)->Clone()));
            if(_nativeclosure(copies.back()) == old_address) {
                reused = true;
                CHECK(_table(v->_roottable)->Set(key, copies.back()), "publish reused native closure address");
                break;
            }
        }
#ifndef __SANITIZE_ADDRESS__
        CHECK(reused, "release build exercises native closure address reuse");
#endif
        CHECK(run(v, _SC("if(native_lifetime(37)!=4551.0) throw \"stale native closure\";")),
            "dead native closure witness rejects stale intrinsic even at reused address");
        SQJitObservation after = observe(v, _SC("native_lifetime"));
        CHECK(after.loop.guard_failures > before.loop.guard_failures,
            "native closure replacement actually fails compiled loop guard");
        printf("[coverage] executed AArch64 native closure lifetime contract (address reuse=%d)\n", reused);
    }
    sq_close(v);
#endif
    return rc;
}

static int floating_contracts(SQVM *v, bool enabled)
{
    int rc = 0;
    SQJitContext &ctx = sqjit_context(v->_sharedstate);
    const SQChar *names[] = {_SC("sqrt"), _SC("sin"), _SC("cos"), _SC("asin"), _SC("acos"),
        _SC("log"), _SC("log10"), _SC("tan"), _SC("atan"), _SC("floor"), _SC("ceil"),
        _SC("exp"), _SC("fabs"), _SC("atan2"), _SC("pow")};
    for(int n = 0; n < 15; ++n) {
        std::basic_string<SQChar> source = _SC("function checked_math(x,y) { return ");
        source += names[n]; source += n < 13 ? _SC("(x) }") : _SC("(x,y) }");
        CHECK(run(v, source.c_str()), "define floating contract");
        const SQFloat values[] = {(SQFloat)0.25, (SQFloat)-0.0, (SQFloat)-3.5,
            std::numeric_limits<SQFloat>::infinity(), std::numeric_limits<SQFloat>::quiet_NaN()};
        for(SQFloat arg : values) {
            SQFloat expected = 0, actual = 0;
            ctx.enabled = false;
            CHECK(call_numeric(v, _SC("checked_math"), arg, (SQFloat)2.5, expected), "interpreter floating reference");
            ctx.enabled = enabled;
            CHECK(call_numeric(v, _SC("checked_math"), arg, (SQFloat)2.5, actual), "native floating result");
            CHECK((std::isnan(expected) && std::isnan(actual)) || !std::memcmp(&expected, &actual, sizeof(SQFloat)),
                "all audited evaluators preserve results, signed zero and exceptional values");
        }
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
        if(enabled) CHECK(observe(v, _SC("checked_math")).frame.successes > 0,
            "floating contracts exercise native evaluation");
#endif
        source = _SC("function checked_math_loop(x,y) { marker(0); local result=0.0; ");
        source += _SC("for(local i=0;i<7;i++) { result=");
        source += names[n]; source += n < 13 ? _SC("(x);") : _SC("(x,y);");
        source += _SC("} return marker(result); }");
        CHECK(run(v, source.c_str()), "define audited evaluator loop contract");
        for(SQFloat arg : values) {
            SQFloat expected = 0, actual = 0;
            ctx.enabled = false;
            CHECK(call_numeric(v, _SC("checked_math_loop"), arg, (SQFloat)2.5, expected),
                "interpreter loop evaluator reference");
            ctx.enabled = enabled;
            CHECK(call_numeric(v, _SC("checked_math_loop"), arg, (SQFloat)2.5, actual),
                "native loop evaluator result");
            CHECK((std::isnan(expected) && std::isnan(actual)) ||
                !std::memcmp(&expected, &actual, sizeof(SQFloat)),
                "loop evaluator preserves the scalar FP ABI and exceptional values");
        }
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
        if(enabled) CHECK(observe(v, _SC("checked_math_loop")).loop.successes > 0,
            "all audited evaluators execute in native loop regions");
#endif
    }
    CHECK(run(v, _SC("function mixed_args_loop(x,y) { marker(0); local sum=0.0; "
        "for(local i=0;i<7;i++) sum+=pow(x,y)+atan2(y,x); return marker(sum+x+y); }")),
        "define mixed-argument evaluator loop");
    {
        SQInteger input = 2;
        SQFloat expected = 0, actual = 0;
        ctx.enabled = false;
        CHECK(call_numeric(v, _SC("mixed_args_loop"), 0, (SQFloat)3.0, expected, &input),
            "interpreter mixed-argument loop reference");
        ctx.enabled = enabled;
        CHECK(call_numeric(v, _SC("mixed_args_loop"), 0, (SQFloat)3.0, actual, &input) &&
            !std::memcmp(&expected, &actual, sizeof(SQFloat)),
            "two-argument FP calls retain and convert both integer/float arguments");
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
        if(enabled) CHECK(observe(v, _SC("mixed_args_loop")).loop.successes > 0,
            "mixed-argument evaluators use native loop execution");
#endif
    }
    CHECK(run(v, _SC("function checked_conversion(x,y) { local value=x+0; return value.tofloat() }")),
        "define signed conversion contract");
    const SQInteger integers[] = {0, 1, -1, 16777215, 16777217, -16777217,
        9007199254740991LL, 9007199254740993LL, -9007199254740993LL,
        std::numeric_limits<SQInteger>::max(), std::numeric_limits<SQInteger>::min()};
    for(SQInteger value : integers) {
        SQFloat actual = 0, expected = (SQFloat)value;
        CHECK(call_numeric(v, _SC("checked_conversion"), 0, 0, actual, &value), "native signed conversion result");
        CHECK(!std::memcmp(&expected, &actual, sizeof(SQFloat)), "conversion preserves sign and rounding at precision boundaries");
    }
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
    if(enabled) CHECK(observe(v, _SC("checked_conversion")).frame.successes > 0,
        "signed conversion executes natively");
#endif
    CHECK(run(v, _SC("function checked_precision(x,y) { return x*1.0000000000009094947017729282379150390625+y-1.0 }")),
        "define binary64 literal and arithmetic contract");
    for(SQFloat input : {1.0, 16777217.0, 1.0e150, -1.0e150}) {
        SQFloat expected = 0, actual = 0;
        ctx.enabled = false;
        CHECK(call_numeric(v, _SC("checked_precision"), input, 0.0000000000009094947017729282379150390625, expected),
            "interpreter binary64 arithmetic reference");
        ctx.enabled = enabled;
        CHECK(call_numeric(v, _SC("checked_precision"), input, 0.0000000000009094947017729282379150390625, actual),
            "native binary64 arithmetic result");
        CHECK(!std::memcmp(&expected, &actual, sizeof(SQFloat)), "native literals and arithmetic preserve binary64 precision");
    }
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
    if(enabled) {
        SQJitObservation o = observe(v, _SC("checked_precision"));
        if(!o.frame.successes) fprintf(stderr, "binary64 native rejection at %lld: %s\n",
            (long long)o.compilation.ip, o.compilation.reason ? o.compilation.reason : "none");
        CHECK(o.frame.successes > 0, "binary64 arithmetic executes natively");
    }
#endif
    return rc;
}

#if SQJIT_HAS_X64_NATIVE
static int scalar_math_contracts(SQVM *v)
{
    int rc = 0;
    auto &ctx = sqjit_context(v->_sharedstate);
    const unsigned saved = _mm_getcsr();
    _mm_setcsr(0x1f80);
    CHECK(run(v, _SC(R"SQ(
        function pair_forward(x,y) { return sin(x) + y * cos(x) }
        function pair_reverse(x,y) { local a=x; return cos(a) - y * sin(x) }
        function pair_changed(x,y) { local s=sin(x); x+=y; return s + cos(x) }
        function pair_separate(x,y) { return sin(x) + cos(y) }
        function pair_branch(x,y) { local s=sin(x); if(y<0.0) x=y; return s + cos(x) }
        function pair_intervening(x,y) { return sin(x) + pow(y, 2.0) + cos(x) }
        function pair_twice(x,y) { return sin(x)*cos(x) + cos(y)*sin(y) }
        function pair_round(x,y) { return floor(x) + ceil(y) + sqrt(fabs(x)) }
        function folded(x,y) { return (sqrt(2.0) + pow(3, 2)) * x + cos(0.0) * y }
        function folded_zero(x,y) { return sin(-0.0) }
        function folded_unused(x,y) { if(x<0.0) return sqrt(-1.0); return y }
        function pair_region(x,y) {
            marker(0)
            local total=0.0
            for(local i=0;i<23;++i) {
                local a=x+i*0.0625
                total += (y+i)*cos(a) - y*sin(a)
            }
            return marker(total)
        }
    )SQ")), "define scalar, paired and folded math functions");

    auto compare = [&](const SQChar *name, SQFloat x, SQFloat y, const SQInteger *integer = nullptr) {
        SQFloat expected = 0, actual = 0;
        ctx.enabled = false;
        CHECK(call_numeric(v, name, x, y, expected, integer), "interpreter math reference");
        ctx.enabled = true;
        CHECK(call_numeric(v, name, x, y, actual, integer), "JIT math result");
        if(std::memcmp(&expected, &actual, sizeof(actual))) {
            scprintf(_SC("math mismatch in %s for %.17g, %.17g\n"), name, x, y);
            ++rc;
        }
    };
    const SQFloat tiny = std::numeric_limits<SQFloat>::denorm_min();
    const SQFloat inf = std::numeric_limits<SQFloat>::infinity();
    for(const SQChar *name : {_SC("pair_forward"), _SC("pair_reverse"), _SC("pair_changed"),
        _SC("pair_separate"), _SC("pair_branch"), _SC("pair_intervening"), _SC("pair_twice"),
        _SC("pair_round"), _SC("folded"), _SC("folded_zero")}) {
        for(SQFloat x : {0.125, -3.25, 0.0, -0.0, tiny, -tiny, 1e120, inf, -inf,
                         std::numeric_limits<SQFloat>::quiet_NaN()})
            compare(name, x, x < 0.0 ? -0.375 : 0.75);
        CHECK(observe(v, name).frame.successes > 0, "native frame executed scalar math");
    }
    const SQInteger wide = ((SQInteger)1 << 53) + 3;
    compare(_SC("pair_reverse"), 0.0, 1.25, &wide);

    ctx.threshold = 4;
    compare(_SC("pair_region"), 0.25, -2.0);
    ctx.threshold = 1;
    auto loop = observe(v, _SC("pair_region")).loop;
    CHECK(loop.successes > 0 && !loop.guard_failures, "reused receiver scratch permits native loop entry");

    auto guarded = [&](const SQChar *name, const SQJitObservation &previous) {
        const auto current = observe(v, name);
        return current.frame.guard_failures > previous.frame.guard_failures ||
            current.direct.guard_failures > previous.direct.guard_failures;
    };
    auto resumed = [&](const SQChar *name, const SQJitObservation &previous) {
        const auto current = observe(v, name);
        return current.frame.successes > previous.frame.successes ||
            current.direct.successes > previous.direct.successes;
    };
    for(unsigned mode : {0x3f80u, 0x5f80u, 0x7f80u, 0x9f80u, 0x1fc0u}) {
        const auto before = observe(v, _SC("folded"));
        const auto phase = observe(v, _SC("pair_forward"));
        _mm_setcsr(mode);
        compare(_SC("folded"), 0.125, -0.25);
        compare(_SC("pair_forward"), -tiny, -0.25);
        compare(_SC("pair_round"), -tiny, tiny);
        CHECK((_mm_getcsr() & 0xffc0u) == mode, "preserve host floating-point controls");
        CHECK(guarded(_SC("folded"), before),
            "changed MXCSR rejected folded code");
#if defined(__GLIBC__) && defined(_GNU_SOURCE)
        CHECK(guarded(_SC("pair_forward"), phase),
            "changed MXCSR rejected combined trigonometric code");
#endif
        // Resume before the next mode so consecutive misses cannot trigger
        // the normal backoff policy and skip checking the next guard.
        _mm_setcsr(0x1f80);
        compare(_SC("folded"), 1.0, -0.25);
        compare(_SC("pair_forward"), 1.0, -0.25);
        CHECK(resumed(_SC("folded"), before) &&
            resumed(_SC("pair_forward"), phase),
            "default mode can use native math again");
    }

    _mm_setcsr(0x1f80);
    SQFloat result = 0;
    CHECK(call_numeric(v, _SC("folded_unused"), 1.0, 4.0, result) && result == 4.0,
        "unreachable domain error remains unexecuted");
    CHECK((_mm_getcsr() & 1u) == 0, "compiling an untaken square root preserves the invalid flag");
    compare(_SC("folded_unused"), -1.0, 4.0);
    const auto phase = observe(v, _SC("pair_forward"));
    const auto before = observe(v, _SC("folded"));
    CHECK(run(v, _SC("saved_cos <- cos; cos = function(x) { return 42.0 }")), "replace paired builtin");
    compare(_SC("pair_forward"), -0.5, 1.0);
    compare(_SC("folded"), 2.5, 1.0);
    CHECK(guarded(_SC("pair_forward"), phase) &&
        guarded(_SC("folded"), before),
        "rebinding the second builtin invalidates both optimized routes");
    CHECK(run(v, _SC("cos = saved_cos; delete saved_cos")), "restore cosine");
    _mm_setcsr(saved);
    return rc;
}
#endif

static int mutating_builtin_contracts(SQVM *v, bool enabled)
{
    int rc = 0;
    // Make the actual delegate tables available to aliasing tests. A store
    // through an ordinary argument can name the same object as a built-in.
    sq_pushroottable(v);
    sq_pushstring(v, _SC("number_methods"), -1); sq_getdefaultdelegate(v, OT_INTEGER);
    CHECK(SQ_SUCCEEDED(sq_newslot(v, -3, SQFalse)), "expose number delegate");
    sq_pushstring(v, _SC("string_methods"), -1); sq_getdefaultdelegate(v, OT_STRING);
    CHECK(SQ_SUCCEEDED(sq_newslot(v, -3, SQFalse)), "expose string delegate");
    sq_pop(v, 1);
    CHECK(run(v, _SC(R"SQ(
        function pack_chars(x,n) {
            local s="";
            for(local i=0;i<n;i++) {
                s+=(x&255).tochar();
                x=x>>>8;
            }
            return s;
        }
        if(pack_chars(0x434241,3)!="ABC") throw "pack warmup";
        local original=number_methods.tochar, calls=0;
        number_methods.tochar=function() {
            calls++;
            if(calls==2) throw "replacement";
            return "x";
        };
        local threw=false;
        try { pack_chars(0x434241,3) } catch(e) { threw=e=="replacement" }
        number_methods.tochar=original;
        if(!threw || calls!=2 || pack_chars(0x434241,3)!="ABC")
            throw "pack delegate guard or restore";
        function transform(a,n) {
            local sum=0.0;
            for(local i=0;i<n;i++) {
                a[i%5]=(i%17).tofloat()+(i%7).tofloat(); sum+=a[i%5];
            }
            return sum;
        }
        function rotate_labels(t,n) {
            marker(0); local sum=0;
            for(local i=0;i<n;i++) {
                local old=t.front; t.front=t.back; t.back=old;
                t.tag=i%2==0 ? "ready" : "waiting";
                sum+=t.tag.len();
            }
            return marker(sum);
        }
        function count_labels(t,n) {
            marker(0); local sum=0;
            for(local i=0;i<n;i++) { t.count=i; sum+=t.text.len(); }
            return marker(sum);
        }
        function invalidate_number(t,n) {
            marker(0); local sum=0.0;
            for(local i=0;i<n;i++) { sum+=(i+1).tofloat(); t.tofloat=17; }
            return marker(sum);
        }
        function invalidate_string(t,n) {
            marker(0); local sum=0;
            for(local i=0;i<n;i++) { sum+=t.text.len(); t.len="changed"; }
            return marker(sum);
        }
        function invalidate_dynamic(t,keys,n) {
            marker(0); local sum=0.0;
            for(local i=0;i<n;i++) {
                sum+=(i+1).tofloat(); local k=keys[i%2]; t[k]=17;
            }
            return marker(sum);
        }
        for(local j=0;j<3;j++) {
            if(transform([0.0,0.0,0.0,0.0,0.0],20)!=196.0) throw "mutating numeric conversions";
            if(rotate_labels({front=[0],back=[1],tag="initial"},20)!=120) throw "mutating string lengths";
            if(count_labels({count=0,text="ready"},20)!=100) throw "invariant length with member writes";
            if(invalidate_number({tofloat=0},3)!=6.0) throw "number alias warmup";
            if(invalidate_string({text="hello",len=""},3)!=15) throw "string alias warmup";
            if(invalidate_dynamic({a=0,b=0},["a","b"],3)!=6.0) throw "dynamic alias warmup";
        }
        if(transform([],0)!=0.0 || rotate_labels({},0)!=0) throw "zero trip entry guards";
    )SQ")), "mutating regions preserve numeric and string built-ins");
#if SQJIT_HAS_X64_NATIVE
    if(enabled) {
        CHECK(observe(v, _SC("pack_chars")).loop.successes > 0,
            "byte packing executes native code before delegate replacement");
        CHECK(observe(v, _SC("transform")).frame.successes > 0, "array mutations execute native conversions");
        for(const SQChar *name : {_SC("rotate_labels"), _SC("count_labels"), _SC("invalidate_number"),
            _SC("invalidate_string"), _SC("invalidate_dynamic")})
            CHECK(observe(v, name).loop.successes > 0, "member mutation alias tests execute native loops");
    }
#endif
    CHECK(run(v, _SC(R"SQ(
        local original_number=number_methods.tofloat, original_string=string_methods.len;
        local caught=false;
        try { invalidate_number(number_methods,3) } catch(e) { caught=true }
        local replaced=number_methods.tofloat==17;
        number_methods.tofloat=original_number;
        if(!caught || !replaced) throw "conversion guard crossed an aliased delegate write";
        string_methods.text <- "hello";
        caught=false; try { invalidate_string(string_methods,3) } catch(e) { caught=true }
        replaced=string_methods.len=="changed";
        string_methods.len=original_string; delete string_methods.text;
        if(!caught || !replaced) throw "length guard crossed an aliased delegate write";
        number_methods.unrelated <- 0;
        caught=false;
        try { invalidate_dynamic(number_methods,["unrelated","tofloat"],3) } catch(e) { caught=true }
        replaced=number_methods.tofloat==17 && number_methods.unrelated==17;
        number_methods.tofloat=original_number; delete number_methods.unrelated;
        if(!caught || !replaced) throw "conversion guard crossed a dynamic delegate write";
        number_methods.tofloat=function() { return 100.0 };
        if(transform([0.0,0.0,0.0,0.0,0.0],20)!=4000.0) throw "conversion entry rebinding";
        number_methods.tofloat=original_number;
        string_methods.len=function() { return 99 };
        if(count_labels({count=0,text="ready"},20)!=1980) throw "hoisted length entry rebinding";
        if(rotate_labels({front=[0],back=[1],tag="initial"},20)!=1980) throw "length entry rebinding";
        string_methods.len=original_string;
    )SQ")), "delegate aliases, dynamic keys and rebinding keep guard placement sound");
    return rc;
}

static int helper_contracts(SQVM *v)
{
    int rc = 0;
    SQFloat x = 4, y = 3, result = -1;
    CHECK(sqjit_math_unary(SQ_NATIVE_MATH_POW, &x, &result) == SQ_JIT_NATIVE_GUARD_FAILED &&
        sqjit_math_binary(SQ_NATIVE_MATH_SQRT, &x, &y, &result) == SQ_JIT_NATIVE_GUARD_FAILED &&
        result == -1, "wrong intrinsic arity preserves output");
    CHECK(sqjit_math_unary(SQ_NATIVE_MATH_SQRT, &x, &result) == SQ_JIT_NATIVE_RETURNED && result == 2,
        "native unary evaluator");
    CHECK(sqjit_math_binary(SQ_NATIVE_MATH_POW, &x, &y, &result) == SQ_JIT_NATIVE_RETURNED && result == 64,
        "native binary evaluator");
    CHECK(sqjit_integer_to_float(-7, &result) == SQ_JIT_NATIVE_RETURNED && result == -7 &&
        sqjit_integer_to_float(7, NULL) == SQ_JIT_NATIVE_GUARD_FAILED, "integer conversion output contract");

    SQObjectPtr key(SQString::Create(v->_sharedstate, _SC("sqrt")));
    SQObjectPtr stack[] = {v->_roottable, SQObjectPtr()};
    SQMemberCache cache;
    CHECK(sqjit_math_guard(stack, 0, &key, SQ_NATIVE_MATH_SQRT, &cache) == SQ_JIT_NATIVE_RETURNED &&
        sqjit_math_guard(stack, 0, &key, SQ_NATIVE_MATH_POW, &cache) == SQ_JIT_NATIVE_GUARD_FAILED,
        "a cached global slot still checks native function identity");
    CHECK(sqjit_math_guard(stack, 1, &key, SQ_NATIVE_MATH_SQRT, &cache) == SQ_JIT_NATIVE_GUARD_FAILED,
        "non-table receiver rejects the intrinsic");
    SQObjectPtr missing(SQString::Create(v->_sharedstate, _SC("missing_intrinsic")));
    CHECK(sqjit_math_guard(stack, 0, &missing, SQ_NATIVE_MATH_SQRT, &cache) == SQ_JIT_NATIVE_GUARD_FAILED,
        "missing member after caching a different key");
    return rc;
}

int main()
{
    int rc = 0;
    rc += native_closure_lifetime_contracts();
    rc += rounding_loop_contracts();
    for(int enabled = 0; enabled < 2; ++enabled) {
        SQVM *v = sq_open(64);
        sq_pushroottable(v); sqstd_register_mathlib(v); sq_pop(v, 1);
        SQJitContext &ctx = sqjit_context(v->_sharedstate);
        ctx.enabled = enabled != 0; ctx.threshold = 1; ctx.trace = ctx.trace_stats = false;
        sqjit_observe_enable(v);
        CHECK(run(v, _SC(
            "function kernel(n) { local sum=0.0; for(local i=0;i<n;i++) { local x=((i%9)+1).tofloat(); sum+=sqrt(x*x)+cos(0.0); }; return sum }\n"
            "function marker(x) { return x }\n"
            "function region(n) { marker(0); local sum=0.0; for(local i=0;i<n;i++) { local x=((i%9)+1).tofloat(); sum+=sqrt(x*x)+cos(0.0); }; return marker(sum) }\n"
            "function simple(x) { return sqrt(x) }\n"
            "function guarded(a,x) { a[0]=a[0]+1; return sqrt(x) }\n"
            "function binary(x,y) { return pow(x,y) }\n"
            "if(binary(2,3)!=8.0) throw \"binary frame warmup\";\n"
            "if(kernel(9)!=54.0 || kernel(18)!=108.0 || region(9)!=54.0 || region(0)!=0.0) throw \"native math loop\";\n"
            "if(simple(4)!=2.0 || simple(9)!=3.0 || simple(9.0)!=3.0 || binary(2,3)!=8.0 || binary(3,2)!=9.0 || binary(3.0,2.0)!=9.0) throw \"numeric arguments\";\n"
            "local a=[0]; if(guarded(a,4)!=2.0 || guarded(a,9)!=3.0 || a[0]!=2) throw \"logged math warmup\";\n"
            "local caught=false; try { simple(true) } catch(e) { caught=true }; if(!caught) throw \"math boolean argument accepted\";\n"
        )), "pure math preserves values and argument checks");
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
        if(enabled) {
            for(const SQChar *name : {_SC("kernel"), _SC("simple"), _SC("binary"), _SC("guarded")}) {
                SQJitObservation o = observe(v, name);
                if(!o.compilation.compiled || !o.frame.successes || !o.direct.successes)
                    scprintf(_SC("route failure: %s, ip=%lld, reason=%s\n"), name,
                        (long long)o.compilation.ip, o.compilation.reason ? o.compilation.reason : "-");
                CHECK(o.frame.successes && o.direct.successes && o.compilation.compiled,
                    "math whole-function frame/direct routes execute");
            }
            CHECK(observe(v, _SC("region")).loop.successes > 0, "math loop region executes");
        }
#endif
        rc += helper_contracts(v);
        rc += floating_contracts(v, enabled != 0);
#if SQJIT_HAS_X64_NATIVE
        if(enabled) rc += scalar_math_contracts(v);
#endif
        rc += mutating_builtin_contracts(v, enabled != 0);
        {
            SQObjectPtr probe_key(SQString::Create(v->_sharedstate, _SC("checked_conversion")));
            SQObjectPtr probe;
            _table(v->_roottable)->Get(probe_key, probe);
            SQClosure *closure = sq_type(probe) == OT_CLOSURE ? _closure(probe) : NULL;
            SQObjectPtr conversion_key(SQString::Create(v->_sharedstate, _SC("tofloat")));
            CHECK(sqjit_number_conversion_guard(closure, &conversion_key) == SQ_JIT_NATIVE_RETURNED,
                "standard unbound conversion passes guard");
            CHECK(sqjit_number_conversion_guard(closure, &probe_key) == SQ_JIT_NATIVE_GUARD_FAILED,
                "missing conversion fails guard");
            sq_getdefaultdelegate(v, OT_INTEGER);
            sq_pushstring(v, _SC("tofloat"), -1);
            CHECK(SQ_SUCCEEDED(sq_get(v, -2)), "save number conversion delegate");
            HSQOBJECT object; sq_getstackobj(v, -1, &object);
            SQObjectPtr saved(object);
            sq_pop(v, 1);
            sq_pushstring(v, _SC("tofloat"), -1);
            sq_newclosure(v, fake_sqrt, 0);
            CHECK(SQ_SUCCEEDED(sq_newslot(v, -3, SQFalse)), "replace number conversion delegate");
            CHECK(run(v, _SC("if(checked_conversion(7,0)!=123.0) throw \"hoisted conversion identity\";")),
                "conversion checks delegate rebinding at native entry");
#if SQJIT_HAS_X64_NATIVE
            if(enabled) CHECK(observe(v, _SC("checked_conversion")).frame.guard_failures +
                observe(v, _SC("checked_conversion")).direct.guard_failures > 0,
                "rebound numeric conversion fails its native guard");
#endif
            sq_pushobject(v, saved); sq_pushroottable(v);
            CHECK(SQ_SUCCEEDED(sq_bindenv(v, -2)), "bind original conversion to a table receiver");
            sq_getstackobj(v, -1, &object); SQObjectPtr bound(object);
            sq_pop(v, 2);
            sq_pushstring(v, _SC("tofloat"), -1); sq_pushobject(v, bound);
            CHECK(SQ_SUCCEEDED(sq_newslot(v, -3, SQFalse)), "install conversion with bound environment");
            CHECK(sqjit_number_conversion_guard(closure, &conversion_key) == SQ_JIT_NATIVE_GUARD_FAILED,
                "a rebound receiver fails the intrinsic guard");
            CHECK(run(v, _SC("local ok=false; try { checked_conversion(7,0); } catch(e) { ok=true; } if(!ok) throw \"conversion bound receiver\";")),
                "same native function with a bound receiver preserves interpreter semantics");
            sq_pushstring(v, _SC("tofloat"), -1); sq_pushobject(v, saved);
            CHECK(SQ_SUCCEEDED(sq_newslot(v, -3, SQFalse)), "restore number conversion delegate");
            sq_pop(v, 1);
        }
        CHECK(run(v, _SC(
            "function overwrite_math(value) { local before=sqrt(4.0); this.sqrt=value; return sqrt(4.0) }\n"
            "local caught=false; try { overwrite_math(1) } catch(e) { caught=true };\n"
            "if(!caught || typeof ::sqrt!=\"integer\") throw \"guard moved across root mutation\";\n"
        )), "callee guards remain after mutations with interpreter-equivalent errors");
#if SQJIT_HAS_X64_NATIVE
        if(enabled) CHECK(observe(v, _SC("overwrite_math")).frame.guard_failures +
            observe(v, _SC("overwrite_math")).direct.guard_failures > 0,
            "mutating math function guard-fails after changing the callee");
#endif
        sq_pushroottable(v); sqstd_register_mathlib(v); sq_pop(v, 1);
        sq_pushroottable(v); sq_pushstring(v, _SC("sqrt"), -1);
        sq_newclosure(v, fake_sqrt, 0); sq_setparamscheck(v, 2, _SC(".n"));
        sq_setnativeclosurename(v, -1, _SC("sqrt"));
        CHECK(SQ_SUCCEEDED(sq_newslot(v, -3, SQFalse)), "replace sqrt with same-named native closure");
        sq_pop(v, 1);
        CHECK(run(v, _SC(
            "local a=[0]; if(simple(4)!=123.0 || guarded(a,4)!=123.0 || a[0]!=1) throw \"callee identity/rollback\";\n"
            "if(kernel(9)!=1116.0 || region(9)!=1116.0) throw \"hoisted intrinsic identity\";\n"
            "function lookalike(x) { return sqrt(x) } if(lookalike(4)!=123.0) throw \"name-based intrinsic recognition\";\n"
        )), "callee replacement falls back with exact side effects");
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
        if(enabled) CHECK(observe(v, _SC("guarded")).direct.guard_failures > 0,
            "rebound intrinsic guard fails after logged mutation");
#endif
#if SQJIT_HAS_X64_NATIVE
        if(enabled) {
            CHECK(observe(v, _SC("kernel")).direct.guard_failures > 0,
                "hoisted whole-function guard checks rebinding at every entry");
            CHECK(observe(v, _SC("region")).loop.guard_failures > 0,
                "hoisted loop guard checks rebinding at every entry");
        }
#endif
        sq_close(v);
    }
    return rc ? 1 : 0;
}
