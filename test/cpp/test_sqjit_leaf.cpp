#include "sqpcheader.h"
#include "sqvm.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqtable.h"
#include "sqstring.h"
#include "jit/sqjit_context.h"
#include "jit/sqjit_observe.h"
#include "jit/sqjit_platform.h"
#include "jit/sqjit_leaf.h"
#include "jit/sqjit.h"
#include "jit/sqjit_backend.h"
#include "jit/sqjit_write_log.h"
#include <cstring>
#include <stdio.h>
#include <initializer_list>
#include <vector>

static bool run(SQVM *v, const SQChar *source)
{
    SQInteger top = sq_gettop(v);
    bool ok = SQ_SUCCEEDED(sq_compilebuffer(v, source, scstrlen(source), _SC("jit-leaf"), SQTrue));
    if(ok) { sq_pushroottable(v); ok = SQ_SUCCEEDED(sq_call(v, 1, SQFalse, SQTrue)); }
    if(!ok) {
        sq_getlasterror(v); const SQChar *error = NULL;
        if(SQ_SUCCEEDED(sq_getstring(v, -1, &error))) scprintf(_SC("FAIL: %s\n"), error);
    }
    sq_settop(v, top); return ok;
}

static SQFunctionProto *prototype(SQVM *v, const SQChar *name)
{
    SQFunctionProto *result = NULL;
    sq_pushroottable(v); sq_pushstring(v, name, -1);
    if(SQ_SUCCEEDED(sq_get(v, -2))) {
        HSQOBJECT object; sq_getstackobj(v, -1, &object);
        if(sq_type(object) == OT_CLOSURE) result = _closure(object)->_function;
        sq_pop(v, 1);
    }
    sq_pop(v, 1); return result;
}

static SQJitObservation observe(SQVM *v, const SQChar *name)
{
    SQJitObservation result = {};
    sqjit_observe_proto(prototype(v, name), result);
    return result;
}
static void debug_hook(HSQUIRRELVM, SQInteger, const SQChar *, SQInteger, const SQChar *) {}

#if SQJIT_HAS_X64_NATIVE
static bool captured_arithmetic(SQVM *vm)
{
    if(!run(vm, _SC(R"(
        function apply_captured(fn,x,flag) { return fn(x,flag) }
        function arithmetic_cases(factor) {
            return [
                @(x,flag) (x*factor)-factor,
                @(x,flag) factor-(x+factor),
                function(x,flag) { local a=factor; return a*a },
                function(x,flag) { local a=factor; local product=a*x; return product-a },
                @(x,flag) (flag ? x+2 : factor)*x,
                @(x,flag) (flag ? x*5 : x-2)-factor
            ]
        }
        arithmetic_leaves <- arithmetic_cases(-7)
    )"))) return false;
    auto *caller = prototype(vm, _SC("apply_captured"));
    if(!caller) return false;
    auto &ctx = sqjit_context(vm->_sharedstate);
    SQJitExecutionScope execution(ctx, vm);
    std::vector<SQObjectPtr> frame(caller->_stacksize);
    frame[0] = vm->_roottable;
    for(SQInteger index = 0; index < 6; ++index) {
        const SQInteger top = sq_gettop(vm);
        sq_pushroottable(vm); sq_pushstring(vm, _SC("arithmetic_leaves"), -1);
        if(SQ_FAILED(sq_get(vm, -2))) return false;
        sq_pushinteger(vm, index);
        if(SQ_FAILED(sq_get(vm, -2))) return false;
        HSQOBJECT leaf; sq_getstackobj(vm, -1, &leaf);
        frame[1] = leaf;
        sq_settop(vm, top);
        frame[2] = SQInteger(1); frame[3] = true;
        SQJitNative code;
        if(!sqjit_backend_compile_proto(caller, frame.data(), nullptr, &code)) return false;
        auto enter = (SQJitNativeObjectFn)code._code.Entry();
        for(SQInteger x : {-19, 0, 6}) for(bool flag : {false, true}) {
            const bool enabled = ctx.enabled;
            ctx.enabled = false;
            sq_pushobject(vm, leaf); sq_pushroottable(vm); sq_pushinteger(vm, x); sq_pushbool(vm, flag);
            SQInteger expected = 0;
            const bool interpreted = SQ_SUCCEEDED(sq_call(vm, 3, SQTrue, SQTrue)) &&
                SQ_SUCCEEDED(sq_getinteger(vm, -1, &expected));
            sq_settop(vm, top);
            ctx.enabled = enabled;
            frame[2] = x; frame[3] = flag; vm->temp_reg = SQInteger(123);
            SQObjectPtr out;
            if(!interpreted || enter(frame.data(), &out, nullptr) != SQ_JIT_NATIVE_RETURNED ||
                sq_type(out) != OT_INTEGER || _integer(out) != expected) {
                printf("capture case %lld x=%lld flag=%d expected=%lld\n",
                    (long long)index, (long long)x, flag, (long long)expected);
                return false;
            }
        }
    }
    return true;
}
#endif

int main()
{
    int failures = 0;
#define CHECK(c, message) do { if(!(c)) { puts("FAIL: " message); ++failures; } } while(0)
    for(int enabled = 0; enabled < 2; ++enabled) {
        SQVM *v = sq_open(64);
        SQJitContext &ctx = sqjit_context(v->_sharedstate);
        ctx.enabled = enabled != 0; ctx.threshold = 1;
        ctx.trace = ctx.trace_stats = false; sqjit_observe_enable(v);
#if SQJIT_HAS_X64_NATIVE
        if(enabled) CHECK(captured_arithmetic(v), "native capture arithmetic matches the interpreter at joins and live uses");
#endif
        CHECK(run(v, _SC(
            "function step(x,y) { return (x*33+y)%97 }\n"
            "function call_step(x,y) { return step(x,y)+1 }\n"
            "function nested_calls(x) { return step(step(x,1),step(x,2)) }\n"
            "function bump(x) { x=x+7; return x }\n"
            "function isolated(x) { local y=bump(x); return x*100+y }\n"
            "function choose(x,y,flag) { local r=0; if(flag) r=x+3; else r=y+2; return r }\n"
            "function call_choose(x,y,flag) { return choose(x,y,flag) }\n"
            "function blend(x,y) { return x*1.5+y }\n"
            "function call_blend(x,y) { return blend(x,y) }\n"
            "function less(x,y) { return x<y }\n"
            "function call_less(x,y) { return less(x,y) }\n"
            "function equal(x,y) { return x==y }\n"
            "function not_equal(x,y) { return x!=y }\n"
            "function equal_literal(x) { return x==17 }\n"
            "function not_equal_literal(x) { return x!=17 }\n"
            "function tail_not_equal(x,y) { return not_equal(x,y) }\n"
            "function call_equal(x,y) { return equal(x,y) }\n"
            "function call_bool_equal(x,y) { return equal(x,y) }\n"
            "function early_return(x) { if(x<0) return -x; if(x==17) return x+1; return x-2 }\n"
            "function call_early_return(x) { return early_return(x) }\n"
            "function division(x,y) { return x/y }\n"
            "function remainder(x,y) { return x%y }\n"
            "function division_loop(x,y) { local kind=typeof x,r=0; for(local i=0;i<4;i++) r+=x/y+x%y; return r }\n"
            "function literal_division(x) { return x/7 }\n"
            "function literal_remainder(x) { return x%7 }\n"
            "function power_division(x) { return x/64 }\n"
            "function power_remainder(x) { return x%64 }\n"
            "function negative_division(x) { return x/-7 }\n"
            "function zero_literal_division(x) { return x/0 }\n"
            "function joined_divisor(x,flag) { local d=7; if(flag) d=11; return x/d }\n"
            "function boolean_divisor(x,flag) { local d=7; if(flag) d=11; return x/d }\n"
            "function boolean_not(x) { return !x }\n"
            "function integer_not(x) { return !x }\n"
            "function boolean_loop(flag,n) { local r=0; for(local i=0;i<n;i++) { if(flag) r++; flag=!flag; } return r }\n"
            "function changing_divisor(x,n) { local d=7,r=0; for(local i=0;i<n;i++) { r+=x/d; d=11; } return r }\n"
            "function logged_division(a,x,y) { a[0]=a[0]+1; return division(x,y) }\n"
            "function logged_step(a,x,y) { a[0]=a[0]+1; return step(x,y) }\n"
            "function prep_mutation(x) { return step((this.step=9),x) }\n"
            "function mixed(flag,x) { if(flag) return x; return true }\n"
            "function mixed_join(flag) { local x=0; if(flag) x=true; return x }\n"
            "function captured() { local n=3; return function(x) { return x+n } }\n"
            "closed <- captured();\n"
            "function impure(x) { this.side=x; return x }\n"
            "function receiver(x) { return this.side+x }\n"
            "function recursive(x) { return recursive(x-1) }\n"
            "function default_arg(x=1) { return x }\n"
            "function varying(...) { return 1 }\n"
            "function has_loop(x) { while(x>0) x=x-1; return x }\n"
            "function barrier(x) { return typeof x }\n"
            "function call_loop(n) { barrier(0); local s=0; for(local i=0;i<n;i++) s+=step(i,1); return s }\n"
            "function volatile_leaf(x) { return x+5 }\n"
            "function volatile_caller(x) { return volatile_leaf(x) }\n"
            "function call_mixed(flag,x) { return mixed(flag,x) }\n"
            "for(local n=0;n<3;n++) {\n"
            " if(call_step(4,2)!=38 || nested_calls(2)!=48 || isolated(4)!=411) throw \"integer call values\";\n"
            " if(call_choose(10,20,true)!=13 || call_choose(10,20,false)!=22) throw \"branch values\";\n"
            " if(call_blend(4,0.5)!=6.5) throw \"mixed float arguments\";\n"
            " if(call_less(1,2)!=true || call_less(2,1)!=false || typeof call_less(1,2)!=\"bool\") throw \"comparison tag\";\n"
            " if(call_equal(1,1)!=true || call_equal(1,2)!=false) throw \"equality values\";\n"
            " if(tail_not_equal(-9,4)!=true || tail_not_equal(4,4)!=false || equal(-9,4)!=false || equal(4,-9)!=false) throw \"independent comparison operands\";\n"
            " if(equal_literal(17)!=true || equal_literal(-9)!=false || not_equal_literal(17)!=false || not_equal_literal(-9)!=true) throw \"literal comparisons\";\n"
            " if(call_bool_equal(true,true)!=true || call_bool_equal(true,false)!=false) throw \"boolean equality\";\n"
            " for(local x=-30;x<30;x++) { local expected=x<0 ? -x : (x==17 ? x+1 : x-2);\n"
            "  if(call_early_return(x)!=expected) throw \"early return branches\"; }\n"
            " local a=[0]; if(logged_division(a,9,2)!=4 || a[0]!=1) throw \"division value\";\n"
            " if(division(17,-3)!=-5 || remainder(-17,-3)!=-2 || division_loop(-17,-3)!=12) throw \"dynamic negative divisor\";\n"
            " foreach(x in [-9223372036854775807-1,-9223372036854775807,-1000003,-998,-64,-8,-7,-1,0,1,7,8,64,998,1000003,9223372036854775807]) {\n"
            "  if(literal_division(x)!=division(x,7) || literal_remainder(x)!=x-division(x,7)*7 ||\n"
            "     negative_division(x)!=division(x,-7) || power_division(x)!=division(x,64) ||\n"
            "     power_remainder(x)!=x-division(x,64)*64) throw \"signed constant division\";\n"
            "  if(joined_divisor(x,0)!=division(x,7) || joined_divisor(x,1)!=division(x,11) ||\n"
            "     changing_divisor(x,9)!=division(x,7)+8*division(x,11)) throw \"divisor changes across control flow\"; }\n"
            " if(boolean_divisor(1001,false)!=143 || boolean_divisor(1001,true)!=91 ||\n"
            "    boolean_loop(true,9)!=5 || boolean_loop(false,9)!=4) throw \"Boolean parameter guards and loop-carried values\";\n"
            " if(boolean_not(false)!=true || boolean_not(true)!=false || typeof boolean_not(false)!=\"bool\") throw \"native NOT result tag\";\n"
            " if(integer_not(0)!=true || integer_not(-9223372036854775807-1)!=false || typeof integer_not(7)!=\"bool\") throw \"integer NOT values and result tag\";\n"
            " local zero_caught=false; try { zero_literal_division(7); } catch(e) { zero_caught=true; }\n"
            " if(!zero_caught) throw \"constant zero divisor lost its error\";\n"
            " a=[0]; if(logged_step(a,4,2)!=37 || a[0]!=1) throw \"logged call value\";\n"
            " local expected=0; for(local i=0;i<20;i++) expected+=(i*33+1)%97;\n"
            " if(call_loop(20)!=expected || volatile_caller(7)!=12) throw \"loop call value\";\n"
            " if(call_mixed(true,3)!=3 || call_mixed(false,3)!=true) throw \"mixed return fallback\";\n"
            "}\n")), "define and warm scalar calls");
#if SQJIT_HAS_X64_NATIVE
        if(enabled) {
            CHECK(observe(v,_SC("division")).direct.successes>0 &&
                observe(v,_SC("remainder")).direct.successes>0 &&
                observe(v,_SC("division_loop")).loop.successes>0,
                "dynamic division runs in native calls and loop regions");
        }
#endif
        CHECK(run(v,_SC(
            "local low=-9223372036854775807-1, errors=0;\n"
            "try { division(low,-1) } catch(e) { if(e==\"integer overflow\") errors++ }\n"
            "try { division_loop(5,0) } catch(e) { if(e==\"division by zero\") errors++ }\n"
            "try { remainder(1,0) } catch(e) { if(e==\"modulo by zero\") errors++ }\n"
            "if(errors!=3 || remainder(low,-1)!=0) throw \"unsafe signed divisor\";\n")),
            "guarded arithmetic replays VM overflow and zero-divisor semantics");
        // Nested native returns may reuse a caller's object-owning temporary
        // (including the prepared callee). Returning scalar tags must release
        // that previous owner rather than overwriting its bits in place.
        SQObjectPtr saved_step;
        CHECK(_table(v->_roottable)->Get(SQObjectPtr(SQString::Create(v->_sharedstate,
            _SC("step"))), saved_step), "retain nested-call target for reference check");
        SQUnsignedInteger root_refs = _refcounted(v->_roottable)->_uiRef;
        SQUnsignedInteger step_refs = _refcounted(saved_step)->_uiRef;
        CHECK(run(v, _SC(
            "for(local n=0;n<50;n++) {\n"
            " if(call_step(4,2)!=38 || nested_calls(2)!=48) throw \"nested integer return\";\n"
            " if(call_blend(4,0.5)!=6.5 || call_less(1,2)!=true) throw \"nested scalar tags\";\n"
            "}\n")), "repeat native scalar returns into reused caller slots");
        CHECK(_refcounted(v->_roottable)->_uiRef == root_refs &&
            _refcounted(saved_step)->_uiRef == step_refs,
            "scalar native returns do not leak overwritten receiver/callee references");
        saved_step.Null();
        SQJitLeafPlan plan;
        CHECK(plan.Build(prototype(v, _SC("choose")), {SQ_JIT_SLOT_UNKNOWN,SQ_JIT_SLOT_INT,SQ_JIT_SLOT_INT,SQ_JIT_SLOT_BOOL}) &&
            plan.return_kind == SQ_JIT_SLOT_INT, "analysis merges scalar branch definitions");
        CHECK(!plan.Build(prototype(v, _SC("mixed")), {SQ_JIT_SLOT_UNKNOWN,SQ_JIT_SLOT_BOOL,SQ_JIT_SLOT_INT}), "mixed return tags rejected");
        CHECK(plan.Build(prototype(v, _SC("mixed")), {SQ_JIT_SLOT_UNKNOWN,SQ_JIT_SLOT_BOOL,SQ_JIT_SLOT_INT}, true) &&
            plan.mixed_returns, "LLVM region tracks independent scalar return tags");
        CHECK(plan.Build(prototype(v, _SC("less")), {SQ_JIT_SLOT_UNKNOWN,SQ_JIT_SLOT_FLOAT,SQ_JIT_SLOT_INT}, true) &&
            !plan.mixed_returns, "LLVM region accepts mixed numeric comparisons and resets return state");
        CHECK(!plan.Build(prototype(v, _SC("less")), {SQ_JIT_SLOT_UNKNOWN,SQ_JIT_SLOT_FLOAT,SQ_JIT_SLOT_INT}),
            "default leaf plans retain integer comparison restriction");
        CHECK(!plan.Build(prototype(v, _SC("mixed_join")), {SQ_JIT_SLOT_UNKNOWN,SQ_JIT_SLOT_BOOL}), "mixed live join tags rejected");
        CHECK(!plan.Build(prototype(v, _SC("bump")), {SQ_JIT_SLOT_UNKNOWN,SQ_JIT_SLOT_BOOL}), "boolean arithmetic rejected");
        for(const SQChar *name : {_SC("impure"),_SC("receiver"),_SC("recursive"),_SC("default_arg"),
            _SC("closed"),_SC("varying"),_SC("has_loop")})
            CHECK(!SQJitLeafPlan::Eligible(prototype(v,name)), "unsupported effects/function shapes rejected");
#if SQJIT_HAS_X64_NATIVE
        CHECK(run(v,_SC(R"SQ(
            function period_sum(start, period, count) {
                local kind = typeof start, total = 0
                for (local i = 0; i < count; ++i) total += (start + i) % period
                return total
            }
            function attenuate(x, c) {
                if (c < 0) return x * 0.5
                if (c > 3) return x * 0.25 + 1.0
                return x - 0.125
            }
            function smooth(samples, n) {
                local width = samples.len(), value = 1.25, sum = 0.25
                for (local i = 0; i < n; ++i) {
                    local old = value
                    value = attenuate(value, samples[i % width])
                    sum += value + old
                }
                return sum + value
            }
            function private_smooth(n) {
                local samples = [-1, 2, 6, 0]
                return smooth(samples, n)
            }
            for (local j = 0; j < 6; ++j) {
                if (period_sum(0, 8, 64) != 224 || period_sum(-19, 8, 10) != -33 ||
                    period_sum(-19, 7, 38) != -5 || period_sum(37, -3, 13) != 13 ||
                    period_sum(1, 1, 20) != 0) throw "signed remainder across periods"
                if (smooth([-1,2,6,0],12) != 19.671875 || smooth([-1,2,6],12) != 18.58154296875 ||
                    smooth([0,0],12) != 12.0 || smooth([1,8,-3,4,0],12) != 26.10968017578125 ||
                    smooth([],0) != 1.5 || private_smooth(12) != 19.671875)
                    throw "floating returns changed an alias or accumulator"
            }
        )SQ")), "changing periods, signed indices and all three floating leaf returns");
        if(enabled) {
            CHECK(observe(v,_SC("period_sum")).loop.successes > 0, "native remainder loop ran");
            CHECK(observe(v,_SC("smooth")).loop.successes > 0, "native multi-return loop ran");
            auto o = observe(v,_SC("private_smooth"));
            CHECK(o.direct.successes + o.frame.successes > 0, "native private call tree ran");
        }
        CHECK(run(v,_SC(R"SQ(
            local caught = false
            try { period_sum(5,0,8) } catch(e) { caught = e == "modulo by zero" }
            if (!caught || period_sum(-9223372036854775807-1,-1,5) != 0) throw "unsafe remainder"
            if (smooth([-1,2.0,6],12) != 18.58154296875) throw "late array element changed tag"
            if (smooth([-1,2,6,0],12) != 19.671875) throw "re-entry after replay"
        )SQ")), "guard failure restores the original state before interpreter replay");
        if(enabled) {
            CHECK(observe(v,_SC("period_sum")).loop.guard_failures > 0, "unsafe divisor guarded out");
            CHECK(observe(v,_SC("smooth")).loop.guard_failures > 0, "element type change guarded out");
        }
        // Enter the OSR fixture after its first backedge, with integer loop temporaries.
        ctx.threshold = 4;
        // A function reached by indexing an array still resolves unqualified
        // names through the array delegate and then its own root table.
        CHECK(run(v,_SC(R"(
            function array_leaf_step(x) { return x * 3 + 1 }
            function array_leaf_total(n=0) {
                local sum = 0
                for (local i = 0; i < n; ++i) sum += array_leaf_step(i)
                return sum
            }
            registered_leaves <- [array_leaf_total]
            for (local j = 0; j < 4; ++j)
                if (registered_leaves[0](32) != 1520) throw "array receiver lookup"
        )")), "array receiver resolves root leaf in a hot loop");
        if(enabled) {
            auto *p = prototype(v,_SC("array_leaf_total"));
            SQObjectPtr caller, receiver;
            _table(v->_roottable)->Get(SQObjectPtr(SQString::Create(v->_sharedstate,_SC("array_leaf_total"))),caller);
            _table(v->_roottable)->Get(SQObjectPtr(SQString::Create(v->_sharedstate,_SC("registered_leaves"))),receiver);
            bool compiled = p && p->_jit && p->_jit->_first_loop.code.Entry() &&
                observe(v,_SC("array_leaf_total")).loop.successes > 0;
            CHECK(compiled,"array receiver with root fallback enters native loop");
            if(compiled) {
                auto &region = p->_jit->_first_loop;
                auto enter = (SQJitNativeLoopFn)region.code.Entry();
                SQInteger self = -1;
                for(SQInteger ip=region.header; ip<region.exit; ++ip)
                    if(p->_instructions[ip].op == _OP_PREPCALLK) self=p->_instructions[ip]._arg3;
                auto probe = [&](bool success, bool wrong_receiver=false) {
                    SQJitExecutionScope scope(ctx,v);
                    std::vector<SQObjectPtr> frame(p->_stacksize,SQObjectPtr(SQInteger(0)));
                    frame[0] = wrong_receiver ? v->_roottable : receiver;
                    frame[1] = SQInteger(4);
                    if(self>=0) frame[self] = frame[0]; // previous iteration's receiver
                    SQInteger next = region.header;
                    SQInteger status = enter(frame.data(),&next,_closure(caller));
                    CHECK(status == (success ? SQ_JIT_NATIVE_RETURNED : SQ_JIT_NATIVE_GUARD_FAILED) &&
                        next == (success ? region.exit : region.header) &&
                        sq_type(frame[2]) == OT_INTEGER && _integer(frame[2]) == (success ? 22 : 0),
                        "guarded root call commits only after receiver and binding checks");
                };
                probe(true);
                probe(false,true);
                CHECK(run(v,_SC("saved_leaf <- array_leaf_step; ::array_leaf_step = @(x) x-1")),
                    "replace root leaf");
                probe(false);
                CHECK(run(v,_SC("if(registered_leaves[0](4)!=2) throw \"new root\"; ::array_leaf_step = saved_leaf")),
                    "replay observes replacement root leaf");
                sq_getdefaultdelegate(v,OT_ARRAY);
                sq_pushstring(v,_SC("array_leaf_step"),-1);
                sq_pushroottable(v); sq_pushstring(v,_SC("less"),-1);
                CHECK(SQ_SUCCEEDED(sq_get(v,-2)),"lookup alternate method");
                sq_remove(v,-2);
                CHECK(SQ_SUCCEEDED(sq_newslot(v,-3,SQFalse)),"shadow root leaf on array delegate");
                probe(false);
                sq_pushstring(v,_SC("array_leaf_step"),-1);
                CHECK(SQ_SUCCEEDED(sq_deleteslot(v,-2,SQFalse)),"restore array delegate");
                sq_pop(v,1);
                probe(true);
            }
        }
        CHECK(run(v, _SC(R"(
            function make_callback(scale, bias) {
                return [@(x) x * scale + bias, function(s) { scale = s }]
            }
            function map_values(fn, offset) {
                local total = 0
                for(local i = 0; i < 16; i++) total += fn(offset + i)
                return total
            }
            function reduce_values(fn, n=0) {
                local total = 0
                for(local i=0; i<n; i++) total += fn(i)
                return total
            }
            function sample_value(fn,x) { return fn(x) }
            function captured_result(fn,n=0) {
                local last = 99
                local read = @() last
                for(local i=0; i<n; i++) last = fn(i)
                return read
            }
            function make_select(flag, half) { return @(x) flag ? x * half : half }
            function make_ternary(a) { return @(x,y,z) x*a + y-z }
            function callback_arms(fn,x,y,z,n=0) {
                local s=0
                for(local i=0; i<n; i++) {
                    if(i == 100) s += fn(x,y,z)
                    if(i == 2) s += fn(x,y,z)
                }
                return s
            }
            function open_loop(n, fn=null) {
                local k=9
                local inner=@(x) k+x
                if(n == -1) return inner
                if(fn == null) fn=inner
                local sum=0
                for(k=0; k<n; k++) sum += fn(2)
                return sum
            }
            cb_a <- make_callback(3,7)
            cb_b <- make_callback(5,-2)
            cb_closed <- open_loop(-1)
            local yes = make_select(true,0.5), no = make_select(false,0.25)
            ternary <- make_ternary(3)
            for(local j=0; j<24; j++) {
                if(map_values(cb_a[0],1) != 520 || map_values(cb_b[0],1) != 648)
                    throw "closures sharing a prototype reused the wrong captures"
                if(reduce_values(cb_a[0],20) != 710 || reduce_values(cb_b[0],20) != 910)
                    throw "wrong native loop result"
                if(sample_value(yes,8) != 4.0 || sample_value(no,8) != 0.25)
                    throw "mixed float and bool captures"
                if(open_loop(24,cb_closed) != 264) throw "closed capture"
                if(captured_result(cb_a[0],20)() != 64 || captured_result(cb_a[0],0)() != 99)
                    throw "escaped caller local must observe the native loop's last write"
                if(callback_arms(ternary,j+4,13,2,24) != (j+4)*3+11 ||
                    callback_arms(ternary,j+4,13,2,2) != 0)
                    throw "untaken arm must not initialize another arm's callback arguments"
            }
            cb_a[1](4)
            if(map_values(cb_a[0],1) != 656) throw "stale capture after another closure wrote it"
        )")), "scalar callback values match the interpreter");
        if(enabled) {
            for(auto name : {_SC("map_values"), _SC("sample_value")}) {
                SQJitObservation o = observe(v,name);
                CHECK(o.compilation.backend == SQ_JIT_BACKEND_X64 && o.direct.successes + o.frame.successes > 0 &&
                    o.direct.guard_failures + o.frame.guard_failures == 0,
                    "different closure instances share native code with fresh capture snapshots");
            }
            CHECK(observe(v,_SC("reduce_values")).loop.successes > 0 &&
                observe(v,_SC("open_loop")).loop.successes > 0, "read-only callbacks execute in native loops");
            CHECK(observe(v,_SC("callback_arms")).loop.successes > 0,
                "conditional three-argument callback executes in the native loop");
            CHECK(observe(v,_SC("captured_result")).loop.successes > 0,
                "a local captured by another closure stays observable after a native loop");
            SQFunctionProto *arms = prototype(v, _SC("callback_arms"));
            SQObjectPtr caller, callback;
            _table(v->_roottable)->Get(SQObjectPtr(SQString::Create(v->_sharedstate, _SC("callback_arms"))), caller);
            _table(v->_roottable)->Get(SQObjectPtr(SQString::Create(v->_sharedstate, _SC("ternary"))), callback);
            SQInteger scratch = -1;
            if(arms && arms->_jit && arms->_jit->_first_loop.code.Entry()) {
                for(SQInteger ip = arms->_jit->_first_loop.header; ip < arms->_jit->_first_loop.exit; ++ip) {
                    const SQInstruction &call = arms->_instructions[ip];
                    if(call.op == _OP_CALL && call._arg3 == 4) {
                        scratch = call._arg2 + 2;
                        break;
                    }
                }
            }
            const bool found_call = arms && scratch >= 0 && scratch < arms->_stacksize &&
                sq_type(caller) == OT_CLOSURE && sq_type(callback) == OT_CLOSURE;
            CHECK(found_call, "locate the dead argument slot in the generated callback loop");
            if(found_call) {
                std::vector<SQObjectPtr> frame(arms->_stacksize, SQObjectPtr(SQInteger(0)));
                frame[0] = v->_roottable;
                frame[1] = callback;
                SQJitExecutionScope scope(ctx, v);
                SQJitWriteLog parent(16, sq_vm_malloc, &ctx);
                SQJitNativeLoopFn enter = (SQJitNativeLoopFn)arms->_jit->_first_loop.code.Entry();
                SQInteger next = arms->_jit->_first_loop.header;
                frame[scratch] = SQInteger(12345);
                CHECK(enter(frame.data(), &next, _closure(caller)) == SQ_JIT_NATIVE_RETURNED &&
                    next == arms->_jit->_first_loop.exit && sq_type(frame[scratch]) == OT_INTEGER &&
                    _integer(frame[scratch]) == 12345, "zero-trip native loop leaves dead scalar scratch untouched");
                SQObjectPtr owner(SQString::Create(v->_sharedstate, _SC("dead callback argument")));
                frame[scratch] = owner;
                next = arms->_jit->_first_loop.header;
                CHECK(enter(frame.data(), &next, _closure(caller)) == SQ_JIT_NATIVE_GUARD_FAILED &&
                    next == arms->_jit->_first_loop.header && sq_type(frame[scratch]) == OT_STRING &&
                    _string(frame[scratch]) == _string(owner) && ctx.active_logs == &parent,
                    "entry retry preserves the dead slot's owner and the active parent journal");
            }
        }
        CHECK(run(v, _SC(R"(
            if(open_loop(24) != 324) throw "open capture observed a stale counter"
            cb_a[1](0.5)
            if(map_values(cb_a[0],1) != 180.0) throw "changed capture type"
            if(map_values(@(x) x - 1,1) != 120) throw "replacement prototype"
            local writes = 0
            local mutator = function(x) { writes++; return x }
            if(map_values(mutator,1) != 136 || writes != 16) throw "callback effect count"
            if(map_values(cb_b[0].bindenv({}),1) != 648) throw "bound closure fallback"
        )")), "changed callback identities, capture types and open outers preserve VM semantics");
        if(enabled) {
            CHECK(observe(v,_SC("open_loop")).loop.guard_failures > 0, "open alias takes the VM path");
            SQJitObservation o = observe(v,_SC("map_values"));
            CHECK(o.frame.guard_failures + o.direct.guard_failures > 0, "changing a capture type guards out");
        }
        ctx.threshold = 1;
        if(enabled) {
            for(const SQChar *name : {_SC("call_step"),_SC("nested_calls"),_SC("isolated"),_SC("call_choose"),
                _SC("call_blend"),_SC("call_less"),_SC("call_equal"),_SC("call_bool_equal"),_SC("call_early_return"),
                _SC("logged_division"),_SC("logged_step"),_SC("volatile_caller")}) {
                SQJitObservation o = observe(v,name);
                if(!o.compilation.compiled || o.compilation.backend != SQ_JIT_BACKEND_X64 || !o.frame.successes || !o.direct.successes) {
                    scprintf(_SC("FAIL: native caller routes: %s\n"),name); ++failures;
                }
            }
            CHECK(observe(v,_SC("call_loop")).loop.successes > 0 && !observe(v,_SC("call_loop")).loop.guard_failures,
                "native loop contains leaf call");
        }
#endif
#if SQJIT_HAS_EXTERNAL_NATIVE
        if(enabled) for(const SQChar *name : {_SC("literal_division"), _SC("literal_remainder"),
            _SC("power_division"), _SC("power_remainder"), _SC("joined_divisor"),
            _SC("changing_divisor"), _SC("boolean_divisor"), _SC("boolean_loop"), _SC("boolean_not"),
            _SC("integer_not"), _SC("negative_division")}) {
            SQJitObservation o = observe(v, name);
            if(!o.frame.successes) scprintf(_SC("scalar route %s: frame=%lld direct=%lld loop=%lld compiled=%d backend=%d ip=%lld reason=%s\n"),
                name, (long long)o.frame.successes, (long long)o.direct.successes, (long long)o.loop.successes,
                (int)o.compilation.compiled, (int)o.compilation.backend,
                (long long)o.compilation.ip, o.compilation.reason ? o.compilation.reason : "none");
            CHECK(o.frame.successes > 0,
                "arithmetic and Boolean cases execute native whole-function code");
        }
        if(enabled) for(const SQChar *name : {_SC("literal_division"),_SC("literal_remainder"),
            _SC("power_division"),_SC("power_remainder")}) {
            SQFunctionProto *p=prototype(v,name);
            CHECK(p && p->_jit && p->_jit->_entry && p->_jit->_entry->_code.Entry(),
                "constant scalar function owns actual generated code");
            if(p && p->_jit && p->_jit->_entry) {
                const SQJitCode &code=p->_jit->_entry->_code;
                bool hardware=false,high=false;
                for(SQInteger offset=0;offset<code.MappedSize();offset+=4) {
                    uint32_t word;memcpy(&word,(const unsigned char *)code.Entry()+offset,4);
                    hardware=hardware || (word&0xffe0fc00u)==0x9ac00c00u;
                    high=high || (word&0xffe0fc00u)==0x9b407c00u;
                }
                CHECK(!hardware,"private scalar constant lowering removes SDIV");
                CHECK(scstrcmp(name,_SC("literal_division")) && scstrcmp(name,_SC("literal_remainder")) || high,
                    "private scalar non-power divisor emits signed high multiply");
            }
        }
#endif
        CHECK(run(v, _SC(
            "if(boolean_not(0)!=true || boolean_not(-7)!=false || boolean_not(null)!=true || boolean_not(0.0)!=true || boolean_not(0.5)!=false) throw \"NOT argument type fallback\";\n"
            "for(local n=0;n<3;n++) { local original=step; local expected=(9*33+2)%97;\n"
            " if(prep_mutation(2)!=expected || step!=9) throw \"prepared callee survives argument mutation\"; step=original; }\n"
            "if(call_blend(4.0,0.5)!=6.5 || call_equal(true,true)!=true || call_equal(true,false)!=false) throw \"argument type fallback\";\n"
            "foreach(y in [-3,0]) { local a=[0]; local caught=false; local value=0; try { value=logged_division(a,9,y) } catch(e) { caught=true };\n"
            " if(a[0]!=1 || (y==0 && !caught) || (y==-3 && (caught || value!=-3))) throw \"callee guard rollback\"; }\n"
            "local original=step; step=function(x,y) { return x-y };\n"
            "if(call_step(4,2)!=3) throw \"callee rebinding\"; local a=[0]; if(logged_step(a,4,2)!=2 || a[0]!=1) throw \"rebound callee rollback\";\n"
            "step=original.bindenv({}); if(call_step(4,2)!=38) throw \"bound callee fallback\"; step=original;\n")), "fallback, parameter binding and rollback");
        SQObjectPtr weak(prototype(v,_SC("volatile_leaf"))->GetWeakRef(OT_FUNCPROTO));
        CHECK(run(v,_SC("volatile_leaf=function(x) { return x+20 }; collectgarbage(); if(volatile_caller(7)!=27) throw \"expired callee\";")), "expired callee falls back");
        CHECK(sq_type(_weakref(weak)->_obj)==OT_NULL, "native dependency does not keep obsolete prototype alive");
#if SQJIT_HAS_X64_NATIVE
        if(enabled) {
            CHECK(observe(v,_SC("logged_division")).direct.guard_failures > 0, "inlined arithmetic guard observed");
            CHECK(observe(v,_SC("logged_step")).direct.guard_failures > 0, "callee guard observed after mutation");
            CHECK(observe(v,_SC("volatile_caller")).direct.guard_failures > 0, "expired prototype guard observed");
            SQJitObservation before = observe(v,_SC("call_step"));
            sq_setnativedebughook(v,debug_hook);
            CHECK(run(v,_SC("if(call_step(4,2)!=38) throw \"debugger\";")), "debugger preserves leaf calls");
            SQJitObservation after = observe(v,_SC("call_step"));
            CHECK(before.direct.successes==after.direct.successes && before.frame.successes==after.frame.successes,
                "debugger suspends caller artifact");
            sq_setnativedebughook(v,NULL);
        }
#endif
        sq_close(v);
    }
    return failures ? 1 : 0;
}
