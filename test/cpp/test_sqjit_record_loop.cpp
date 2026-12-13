// Exercise the OSR entry directly as well as the VM's callback retry policy.
#include "sqpcheader.h"
#include "sqvm.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqarray.h"
#include "sqtable.h"
#include "sqclass.h"
#include "sqstring.h"
#include "jit/sqjit_context.h"
#include "jit/sqjit_backend.h"
#include "jit/sqjit_observe.h"
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>
#include <vector>

namespace {
int failures = 0;
#define CHECK(c) do { if(!(c)) { ++failures; std::fprintf(stderr, "FAIL line %d: %s\n",__LINE__,#c); } } while(0)

SQObjectPtr root(SQVM *vm, const char *name)
{
    SQObjectPtr obj;
    CHECK(_table(vm->_roottable)->Get(SQObjectPtr(SQString::Create(vm->_sharedstate,name)),obj));
    return obj;
}

bool script(SQVM *vm, const std::string &source, SQInteger &answer)
{
    if(SQ_FAILED(sq_compilebuffer(vm,source.c_str(),source.size(),"record-loop",SQTrue))) return false;
    sq_pushroottable(vm);
    if(SQ_FAILED(sq_call(vm,1,SQTrue,SQTrue)) || SQ_FAILED(sq_getinteger(vm,-1,&answer))) return false;
    sq_pop(vm,2);
    return true;
}

SQInteger field(const SQObjectPtr &o, int slot)
{
    auto &v = _instance(o)->_values[slot];
    CHECK(sq_type(v) == OT_INTEGER);
    return _integer(v);
}

void check_call_window(SQVM *vm)
{
    SQInteger result = 0;
    if(!script(vm, R"SQ(
        function adjusted(x, i) {
            if (i < 5) return x + 3
            return x - 1
        }
        function accumulate(data, n) {
            local sum = 0
            for (local i = 0; i < n; ++i) sum += adjusted(data[i & 1], i)
            return sum
        }
        function occasional(data, n) {
            local sum = 0
            for (local i = 0; i < n; ++i) {
                if (i < 5) sum += adjusted(data[i & 1], i)
            }
            return sum
        }
        samples2 <- [4, 6]
        return accumulate(samples2, 128) + occasional(samples2, 128)
    )SQ", result)) { CHECK(false); return; }
    CHECK(result == 512 + 20 + 39);
    auto adjusted = root(vm,"adjusted");
    const auto childSize = _closure(adjusted)->_function->_stacksize;
    SQJitExecutionScope scope(sqjit_context(vm->_sharedstate),vm);
    for(bool conditional : {false, true}) {
        auto fn = root(vm,conditional ? "occasional" : "accumulate");
        auto *p = _closure(fn)->_function;
        if(!p->_jit || !p->_jit->_first_loop.code || !p->_jit->_first_loop.has_succeeded) {
            CHECK(false); continue;
        }
        auto &loop = p->_jit->_first_loop;
        auto entry = (SQJitNativeLoopFn)loop.code.Entry();
        CHECK(vm->EnterFrame(0,p->_stacksize,false));
        vm->ci->_closure = fn;
        auto *s = vm->_stack._vals;
        s[0] = vm->_roottable; s[1] = root(vm,"samples2"); s[2] = SQInteger(8);
        s[3] = SQInteger(30); s[4] = SQInteger(5);
        auto *spill = s + p->_stacksize;
        SQInteger next = loop.header;
        auto miss = [&]() {
            CHECK(entry(s,&next,_closure(fn)) == SQ_JIT_NATIVE_GUARD_FAILED);
            CHECK(next == loop.header && _integer(s[3]) == 30 && _integer(s[4]) == 5);
        };
        // A previous sibling call can leave a scalar above the frame.
        // An optional callee, a retained object or a later failed check
        // must leave that part of the caller's stack untouched.
        spill[0] = SQArray::Create(vm->_sharedstate,0);
        miss();
        CHECK(sq_type(spill[0]) == OT_ARRAY);
        spill[0] = SQFloat(2.5);
        if(conditional) {
            miss();
            CHECK(sq_type(spill[0]) == OT_FLOAT && _float(spill[0]) == 2.5);
        } else {
            // The private graph frame can be larger than the VM call window.
            spill[childSize] = SQInteger(91);
            miss();
            CHECK(sq_type(spill[0]) == OT_FLOAT && _float(spill[0]) == 2.5);
            CHECK(sq_type(spill[childSize]) == OT_INTEGER && _integer(spill[childSize]) == 91);
            spill[childSize].Null();
            CHECK(entry(s,&next,_closure(fn)) == SQ_JIT_NATIVE_RETURNED);
            CHECK(next == loop.exit && _integer(s[3]) == 43 && _integer(s[4]) == 8);
            CHECK(sq_type(spill[0]) == OT_NULL);
        }
        spill[0].Null();
        vm->LeaveFrame();
    }
}

#if SQJIT_HAS_EXTERNAL_NATIVE || SQJIT_HAS_X64_NATIVE
void check_key_choices(SQVM *vm)
{
    SQInteger result = 0;
    if(!script(vm, R"SQ(
        class Selector { column = "east" }
        function choose_column(which) {
            local row = { east = 10, west = 40, label = "row" }
            local alias = row, selector = Selector()
            local key = selector.column
            if (which == 1) key = "west"
            if (which == 2) key = "absent"
            local value = (row[key] += 3)
            return value + alias.east * 10 + alias.west
        }
        selector_instance <- Selector()
        return 1
    )SQ", result)) { CHECK(false); return; }
    auto fn = root(vm,"choose_column"), selector = root(vm,"Selector");
    auto *cl = _closure(fn);
    SQObjectPtr frame[] = {vm->_roottable, SQObjectPtr(SQInteger(0))};
    SQJitNative code;
    if(!sqjit_backend_compile_proto(cl->_function, frame, cl, &code, true) ||
       !code._code.Entry() || code._stack_storage_slots != 2) {
        CHECK(false);
        return;
    }
    SQJitExecutionScope scope(sqjit_context(vm->_sharedstate),vm);
    auto entry = (SQJitNativeObjectFn)code._code.Entry();
    auto run = [&](SQInteger choice, SQInteger expected) {
        frame[1] = choice;
        SQObjectPtr out(SQInteger(-1));
        const auto status = entry(frame,&out,cl);
        CHECK(status == (expected < 0 ? SQ_JIT_NATIVE_GUARD_FAILED : SQ_JIT_NATIVE_RETURNED));
        CHECK(sq_type(out) == OT_INTEGER && _integer(out) == expected);
        CHECK(sq_type(frame[1]) == OT_INTEGER && _integer(frame[1]) == choice);
    };
    run(0,183);
    run(1,186);
    run(2,-1); // A valid literal can still name an absent field.
    run(1,186);
    auto &initial = _class(selector)->_defaultvalues[0].val;
    SQObjectPtr saved = initial;
    initial = SQString::Create(vm->_sharedstate,"west");
    run(0,-1);
    initial = saved;
    run(0,183);
}
#endif

#if SQJIT_HAS_EXTERNAL_NATIVE
void check_cyclic_index(SQVM *vm)
{
    SQInteger result = 0;
    if(!script(vm, R"SQ(
        class Reader {
            visits = 0
            function accept(value) {
                this.visits = this.visits + 1
                return value
            }
        }
        function sample_window(data, reader, n, width) {
            local sum = 0
            for (local i = 0; i < n; ++i) sum += reader.accept(data[i % width])
            return sum
        }
        readings <- [2, 5, 11, 17]
        short_readings <- [7, 9]
        reader <- Reader()
        return sample_window(readings, reader, 1024, 4)
    )SQ", result)) { CHECK(false); return; }
    CHECK(result == 8960);
    auto fn = root(vm, "sample_window"), reader = root(vm, "reader");
    auto *p = _closure(fn)->_function;
    if(!p->_jit || !p->_jit->_first_loop.code || !p->_jit->_first_loop.has_succeeded) {
        CHECK(false);
        return;
    }
    auto &loop = p->_jit->_first_loop;
    auto entry = (SQJitNativeLoopFn)loop.code.Entry();
    SQJitExecutionScope scope(sqjit_context(vm->_sharedstate), vm);
    CHECK(vm->EnterFrame(0, p->_stacksize, false));
    vm->ci->_closure = fn;
    auto *s = vm->_stack._vals;
    s[0] = vm->_roottable;
    s[1] = root(vm, "readings");
    s[2] = reader;
    s[3] = SQInteger(13);
    s[5] = SQInteger(19);
    vm->temp_reg = SQInteger(42);
    SQInteger next = loop.header;
    auto miss = [&](SQInteger width, SQInteger start) {
        s[4] = width;
        s[6] = start;
        CHECK(entry(s, &next, _closure(fn)) == SQ_JIT_NATIVE_GUARD_FAILED);
        CHECK(next == loop.header && field(reader, 0) == 1024 && _integer(vm->temp_reg) == 42);
        CHECK(_integer(s[5]) == 19 && _integer(s[6]) == start);
    };
    // Even an in-bounds non-power-of-two divisor invalidates a masked index.
    miss(3, 0);
    miss(0, 0);
    miss(-4, 0);
    miss(4, -1);
    s[1] = root(vm, "short_readings");
    miss(4, 0);
    // Accept a different power of two and resume at an odd index.
    s[4] = SQInteger(2);
    s[6] = SQInteger(3);
    // Formatting between calls can leave an interned string in a dead
    // argument slot. Only the weakly observed last owner needs a guard.
    s[7] = SQString::Create(vm->_sharedstate, "previous formatted reading");
    CHECK(_string(s[7])->_instringtable && _string(s[7])->_uiRef == 1);
    {
        SQObjectPtr observer(_string(s[7])->GetWeakRef(OT_STRING));
        miss(2, 3);
        CHECK(sq_type(_weakref(observer)->_obj) == OT_STRING);
    }
    CHECK(entry(s, &next, _closure(fn)) == SQ_JIT_NATIVE_RETURNED);
    CHECK(next == loop.exit && _integer(s[5]) == 99 && _integer(s[6]) == 13);
    CHECK(sq_type(s[7]) == OT_NULL);
    CHECK(field(reader, 0) == 1034);
    vm->LeaveFrame();
}

void check_record_inputs(SQVM *vm)
{
    SQInteger result = 0;
    if(!script(vm, R"SQ(
        function quote_line(opts, empty) {
            local row = { units = opts.quantity }
            if (opts.discount) row.units -= opts.delta
            if (empty) row = {}
            row.units *= 2
            return row.units * opts.price
        }
        prices <- { quantity = 7, delta = 3, discount = true, price = 0.5 }
        updated <- { price = 0.25, discount = false, delta = 13, quantity = 18 }
        quotes <- [quote_line]
        return 1
    )SQ", result)) { CHECK(false); return; }
    auto fn = root(vm, "quote_line");
    auto *cl = _closure(fn);
    SQObjectPtr frame[] = {root(vm, "quotes"), root(vm, "prices"), SQObjectPtr(false)};
    SQJitNative code;
    if(!sqjit_backend_compile_proto(cl->_function, frame, cl, &code, true) ||
       !code._code.Entry() || code._stack_storage_slots != 3) {
        CHECK(false);
        return;
    }
    SQJitExecutionScope scope(sqjit_context(vm->_sharedstate), vm);
    auto entry = (SQJitNativeObjectFn)code._code.Entry();
    SQObjectPtr out;
    auto hit = [&](SQFloat expected) {
        CHECK(entry(frame, &out, cl) == SQ_JIT_NATIVE_RETURNED);
        CHECK(sq_type(out) == OT_FLOAT && _float(out) == expected);
    };
    auto miss = [&]() {
        out = SQInteger(123);
        CHECK(entry(frame, &out, cl) == SQ_JIT_NATIVE_GUARD_FAILED);
        CHECK(sq_type(out) == OT_INTEGER && _integer(out) == 123);
    };
    hit(4);
    frame[1] = root(vm, "updated");
    hit(9);
    // The private compound store must guard the presence bit, even if
    // another allocation site populated the same field on this path.
    frame[2] = true;
    miss();
    frame[2] = false;
    SQObjectPtr key(SQString::Create(vm->_sharedstate, "quantity"));
    auto *options = _table(frame[1]);
    CHECK(options->Set(key, SQObjectPtr(SQFloat(22))));
    miss();
    options->Remove(key);
    miss();
    CHECK(options->NewSlot(key, SQObjectPtr(SQInteger(22))));
    hit(11);
    frame[1] = frame[0];
    miss();
}
#endif

void check_array_receiver(SQVM *vm, bool enabled)
{
    SQInteger result = 0;
    CHECK(script(vm, R"SQ(
        class VisitCount { count = 0 }
        function add_visit(counter, i) {
            counter.count = counter.count + 1
            return i + 1
        }
        function skip_visit(counter, i) { return 7 }
        function visit_all(counter, n) {
            local total = 0
            for (local i = 0; i < n; ++i) total += add_visit(counter, i)
            return total
        }
        visits <- VisitCount()
        commands <- ["visit", visit_all, null]
        return commands[1](visits, 64)
    )SQ", result));
    CHECK(result == 2080);
    auto loopFn = root(vm, "visit_all"), visits = root(vm, "visits");
    CHECK(field(visits, 0) == 64);
    if(enabled) {
        SQJitObservation stats{};
        auto *p = _closure(loopFn)->_function;
        CHECK(sqjit_observe_proto(p, stats) && stats.loop.successes > 0);
        if(!p->_jit || !p->_jit->_first_loop.code) {
            CHECK(false);
            return;
        }
        auto &loop = p->_jit->_first_loop;
        auto fn = (SQJitNativeLoopFn)loop.code.Entry();
        SQJitExecutionScope scope(sqjit_context(vm->_sharedstate), vm);
        CHECK(vm->EnterFrame(0, p->_stacksize, false));
        vm->ci->_closure = loopFn;
        auto *s = vm->_stack._vals;
        s[0] = vm->_roottable;
        s[1] = visits;
        s[2] = SQInteger(9);
        s[3] = SQInteger(17);
        s[4] = SQInteger(6);
        SQInteger next = loop.header;
        CHECK(fn(s, &next, _closure(loopFn)) == SQ_JIT_NATIVE_GUARD_FAILED);
        CHECK(next == loop.header && _integer(s[3]) == 17 && _integer(s[4]) == 6 && field(visits, 0) == 64);
        s[0] = root(vm, "commands");
        CHECK(fn(s, &next, _closure(loopFn)) == SQ_JIT_NATIVE_RETURNED);
        CHECK(next == loop.exit && _integer(s[3]) == 41 && _integer(s[4]) == 9 && field(visits, 0) == 67);
        vm->LeaveFrame();
    }
    // Replacing the root function or shadowing it on the array delegate
    // must change even a previously compiled loop's behavior.
    CHECK(script(vm, R"SQ(
        local saved = add_visit
        ::add_visit = skip_visit
        local answer = commands[1](visits, 64)
        ::add_visit = saved
        return answer
    )SQ", result));
    CHECK(result == 448);
    sq_getdefaultdelegate(vm, OT_ARRAY);
    sq_pushstring(vm, _SC("add_visit"), -1);
    sq_pushobject(vm, root(vm, "skip_visit"));
    CHECK(SQ_SUCCEEDED(sq_rawset(vm, -3)));
    sq_pop(vm, 1);
    CHECK(script(vm, "return commands[1](visits, 64)", result));
    CHECK(result == 448 && field(visits, 0) == (enabled ? 67 : 64));
}

void check_constructor_shadow(SQVM *vm, bool enabled)
{
    SQInteger result = 0;
    CHECK(script(vm, R"SQ(
        class SampleBox {
            value = 0
            constructor(i) { this.value = i }
        }
        class OffsetBox {
            value = 0
            constructor(i) { this.value = i + 1000 }
        }
        class Reader {
            last = null
            function take(i) {
                local sample = SampleBox(i)
                this.last = sample
                return sample.value
            }
        }
        function read_values(reader, n) {
            local sum = 0
            for (local i = 0; i < n; ++i) sum += reader.take(i & 7)
            return sum
        }
        reader <- Reader()
        reader.last = SampleBox(0)
        return read_values(reader, 64)
    )SQ", result));
    CHECK(result == 224);
    auto loop = root(vm, "read_values");
    if(enabled) {
        SQJitObservation obs{};
        CHECK(sqjit_observe_proto(_closure(loop)->_function, obs));
        CHECK(obs.loop.successes > 0);
    }
    // A class on the instance delegate wins over the previously resolved
    // global, even if SampleBox was already locked before compilation.
    sq_getdefaultdelegate(vm, OT_INSTANCE);
    sq_pushstring(vm, _SC("SampleBox"), -1);
    sq_pushobject(vm, root(vm, "OffsetBox"));
    CHECK(SQ_SUCCEEDED(sq_rawset(vm, -3)));
    sq_pop(vm, 1);
    CHECK(script(vm, "return read_values(reader, 64)", result));
    CHECK(result == 64224);
}

void check_entries(SQVM *vm)
{
    auto &ctx = sqjit_context(vm->_sharedstate);
    auto fold = root(vm,"fold"), sample = root(vm,"sample"), rejected = root(vm,"rejected");
    auto pool = root(vm,"pair"), alt = root(vm,"alt"), rotating = root(vm,"rotating");
    auto *p = _closure(fold)->_function;
    auto *direct = _closure(rotating)->_function;
    SQJitObservation stats{};
    CHECK(sqjit_observe_proto(p,stats));
    // Four invocations of the same unsupported callback give one rejection.
    // Changing the target must allow a second compilation at this header.
    CHECK(stats.loop_compile_attempts == 2 && stats.loop.successes > 0);
    CHECK(sqjit_observe_proto(direct,stats) && stats.loop.successes > 0);
    if(!p->_jit || !direct->_jit || !p->_jit->_first_loop.code || !direct->_jit->_first_loop.code ||
       p->_stacksize != 9 || direct->_stacksize != 8) {
        CHECK(false);
        return;
    }
    auto &loop = p->_jit->_first_loop;
    auto fn = (SQJitNativeLoopFn)loop.code.Entry();
    auto *a = _array(pool);
    SQObjectPtr x = a->_values[0], y = a->_values[1];
    auto clear = [&]() {
        for(auto *o : {&x,&y}) {
            _instance(*o)->_values[0] = SQInteger(1);
            _instance(*o)->_values[1] = SQInteger(0);
        }
    };
    clear();
    SQJitExecutionScope scope(ctx,vm);
    CHECK(vm->EnterFrame(0,p->_stacksize,false));
    vm->ci->_closure = fold;
    auto *s = vm->_stack._vals;
    s[0] = vm->_roottable;
    s[1] = pool;
    s[2] = sample;
    s[3] = SQInteger(16);
    s[4] = SQInteger(23);
    s[5] = SQInteger(7);
    vm->temp_reg = SQInteger(912);
    auto miss = [&]() {
        SQInteger next = loop.header;
        CHECK(fn(s,&next,_closure(fold)) == SQ_JIT_NATIVE_GUARD_FAILED);
        CHECK(next == loop.header && _integer(s[4]) == 23 && _integer(s[5]) == 7);
        CHECK(field(x,0) == 1 && field(x,1) == 0 && field(y,0) == 1);
        CHECK(sq_type(vm->temp_reg) == OT_INTEGER && _integer(vm->temp_reg) == 912);
    };
    s[2] = rejected; miss(); s[2] = sample;
    s[3] = SQFloat(16.0); miss(); s[3] = SQInteger(16);
    a->_values[1] = alt; miss();
    a->_values[1].Null(); miss();
    a->Resize(1); miss(); a->Append(y);
    _instance(y)->_values[1] = SQFloat(9.5); miss();
    CHECK(sq_type(_instance(y)->_values[1]) == OT_FLOAT && _float(_instance(y)->_values[1]) == 9.5);
    _instance(y)->_values[1] = SQInteger(0);
    // No store is allowed even if only the last preflight check fails.
    s[p->_stacksize] = SQInteger(99); miss(); s[p->_stacksize].Null();
    s[6] = SQArray::Create(vm->_sharedstate,0); s[7] = s[6]; miss();
    CHECK(sq_type(s[6]) == OT_ARRAY && _array(s[6]) == _array(s[7]));
    s[6].Null(); s[7].Null();
    SQInteger next = loop.header;
    CHECK(fn(s,&next,_closure(fold)) == SQ_JIT_NATIVE_RETURNED);
    CHECK(next == loop.exit && _integer(s[5]) == 16 && _integer(s[6]) == 15);
    SQInteger expected[] = {1,1}, hits[] = {0,0};
    SQInteger total = 23;
    for(int i = 7; i < 16; ++i) {
        expected[i & 1] += (i << 2) ^ (i >> 3);
        ++hits[i & 1];
        expected[(i >> 1) & 1] += 4;
        ++hits[(i >> 1) & 1];
        total += expected[(i >> 1) & 1];
    }
    CHECK(_integer(s[4]) == total && field(x,0) == expected[0] && field(y,0) == expected[1]);
    CHECK(field(x,1) == hits[0] && field(y,1) == hits[1]);
    // Rebind both elements to the same object after compilation. Both calls
    // must see all earlier writes, even if the second index differs.
    clear();
    a->_values[1] = x;
    s[3] = SQInteger(257); s[4] = SQInteger(0); s[5] = SQInteger(0);
    next = loop.header;
    CHECK(fn(s,&next,_closure(fold)) == SQ_JIT_NATIVE_RETURNED);
    SQInteger level = 1;
    total = 0;
    for(int i = 0; i < 257; ++i) {
        level = (level + ((i << 2) ^ (i >> 3)) + 4) & 65535;
        total += level;
    }
    CHECK(next == loop.exit && _integer(s[4]) == total && _integer(s[5]) == 257);
    CHECK(field(x,0) == level && field(x,1) == 514 && field(y,1) == 0);

    // A second callback at the same loop header selects a new version.
    // The two closures are distinct, but both writes target the same cell.
    auto routes = root(vm,"routes"), dispatch = root(vm,"dispatch");
    auto *handlers = _array(_instance(routes)->_values[0]);
    auto first = handlers->_values[0], second = handlers->_values[1];
    auto *cell = _outer(_closure(first)->_outervalues[0]);
    CHECK(_closure(first) != _closure(second));
    CHECK(cell == _outer(_closure(second)->_outervalues[0]));
    s[1] = routes;
    s[2] = dispatch;
    auto runRoutes = [&]() {
        s[3] = SQInteger(100); s[4] = SQInteger(23); s[5] = SQInteger(7);
        next = loop.header;
        total = 23;
        level = _integer(cell->_value);
        for(int i = 7; i < 100; ++i) {
            level = (level * 3 + i + 5) & 65535;
            total += level;
        }
        CHECK(fn(s,&next,_closure(fold)) == SQ_JIT_NATIVE_RETURNED);
        CHECK(next == loop.exit && _integer(s[4]) == total && _integer(s[5]) == 100);
        CHECK(_integer(cell->_value) == level);
    };
    runRoutes();
    auto missRoutes = [&]() {
        s[4] = SQInteger(23); s[5] = SQInteger(7);
        next = loop.header;
        CHECK(fn(s,&next,_closure(fold)) == SQ_JIT_NATIVE_GUARD_FAILED);
        CHECK(next == loop.header && _integer(s[4]) == 23 && _integer(s[5]) == 7);
    };
    handlers->_values[1] = rejected;
    missRoutes();
    CHECK(_integer(cell->_value) == level);
    handlers->_values[1] = first;
    cell->_value = SQFloat(1.5);
    missRoutes();
    CHECK(sq_type(cell->_value) == OT_FLOAT && _float(cell->_value) == 1.5);
    cell->_value = level;
    runRoutes();
    vm->LeaveFrame();

    auto &wheel = direct->_jit->_first_loop;
    auto drive = (SQJitNativeLoopFn)wheel.code.Entry();
    CHECK(vm->EnterFrame(0,direct->_stacksize,false));
    vm->ci->_closure = rotating;
    s = vm->_stack._vals;
    s[0] = vm->_roottable; s[1] = pool; s[2] = SQInteger(3);
    s[3] = SQInteger(0); s[4] = SQInteger(-1);
    next = wheel.header;
    CHECK(drive(s,&next,_closure(rotating)) == SQ_JIT_NATIVE_GUARD_FAILED);
    CHECK(next == wheel.header && _integer(s[4]) == -1 && field(x,1) == 514);
    const auto limit = std::numeric_limits<SQInteger>::max();
    s[2] = limit; s[4] = limit-1;
    CHECK(drive(s,&next,_closure(rotating)) == SQ_JIT_NATIVE_RETURNED);
    CHECK(next == wheel.exit && _integer(s[4]) == limit && field(x,1) == 515);
    vm->LeaveFrame();
}

void check_tables(SQVM *vm)
{
    auto sweep = root(vm,"sweep"), tally = root(vm,"tally");
    auto *rowsFn = _closure(sweep)->_function, *keysFn = _closure(tally)->_function;
    SQJitObservation stats{};
    for(auto *p : {rowsFn,keysFn}) {
        if(!sqjit_observe_proto(p,stats) || !stats.loop.successes || !p->_jit ||
           !p->_jit->_first_loop.code) {
            CHECK(false);
            return;
        }
    }
    if(rowsFn->_stacksize != 10 || keysFn->_stacksize != 11) {
        CHECK(false);
        return;
    }
    SQJitExecutionScope scope(sqjit_context(vm->_sharedstate),vm);
    auto &rowsLoop = rowsFn->_jit->_first_loop;
    auto run = (SQJitNativeLoopFn)rowsLoop.code.Entry();
    auto rows = root(vm,"rows");
    auto &values = _array(rows)->_values;
    SQObjectPtr value(SQString::Create(vm->_sharedstate,"value"));
    SQObjectPtr step(SQString::Create(vm->_sharedstate,"step"));
    auto balance = [&](int k) -> SQInteger & {
        return _integer(*_table(values[k])->GetRawSlot(value));
    };
    for(int k = 0; k < 3; ++k) balance(k) = k;
    CHECK(vm->EnterFrame(0,rowsFn->_stacksize,false));
    vm->ci->_closure = sweep;
    auto *s = vm->_stack._vals;
    s[0] = vm->_roottable; s[1] = rows;
    s[2] = SQInteger(37); s[3] = SQInteger(3); s[4] = SQInteger(2);
    s[5] = SQInteger(7); s[6] = SQInteger(5);
    vm->temp_reg = SQInteger(90);
    auto miss = [&]() {
        SQInteger next = rowsLoop.header;
        CHECK(run(s,&next,_closure(sweep)) == SQ_JIT_NATIVE_GUARD_FAILED);
        CHECK(next == rowsLoop.header && _integer(s[5]) == 7 && _integer(s[6]) == 5);
        CHECK(sq_type(s[7]) == OT_NULL && _integer(vm->temp_reg) == 90);
        for(int k = 0; k < 3; ++k) CHECK(balance(k) == k);
    };
    for(int width : {-1,0,4,4097}) { s[3] = SQInteger(width); miss(); }
    s[3] = SQInteger(3);
    s[4] = SQInteger(-1); miss();
    const auto limit = std::numeric_limits<SQInteger>::max();
    s[4] = limit - 50; miss(); // First index fits, a later addition would wrap.
    s[4] = SQInteger(2);
    s[2] = limit; miss(); s[2] = SQInteger(37);
    auto *last = _table(values[2]);
    last->_jit_epoch_guard = true; miss(); last->_jit_epoch_guard = false;
    last->Remove(step); miss();
    last->NewSlot(step, SQObjectPtr(SQFloat(3.5))); miss();
    // Force a new node layout and change the reachable range between calls.
    for(int k = 0; k < 100; ++k) last->NewSlot(SQObjectPtr(SQInteger(k)),value);
    *last->GetRawSlot(step) = SQInteger(8);
    for(int width : {3,1,2,3}) {
        SQInteger expected[] = {balance(0), balance(1), balance(2)};
        SQInteger increments[] = {3,4,8};
        SQInteger total = 7;
        int index = -1;
        for(int i = 5; i < 37; ++i) {
            index = (i * 5 + 2) % width;
            expected[index] += increments[index];
            total += expected[index];
        }
        s[3] = SQInteger(width); s[5] = SQInteger(7); s[6] = SQInteger(5);
        SQInteger next = rowsLoop.header;
        CHECK(run(s,&next,_closure(sweep)) == SQ_JIT_NATIVE_RETURNED);
        CHECK(next == rowsLoop.exit && _integer(s[5]) == total && _integer(s[6]) == 37);
        for(int k = 0; k < 3; ++k) CHECK(balance(k) == expected[k]);
        CHECK(sq_type(s[7]) == OT_TABLE && _table(s[7]) == _table(values[index]));
        CHECK(_integer(vm->temp_reg) == expected[index]);
    }
    vm->LeaveFrame();

    auto &keyLoop = keysFn->_jit->_first_loop;
    auto count = (SQJitNativeLoopFn)keyLoop.code.Entry();
    auto keys = root(vm,"keys"), totals = root(vm,"totals");
    auto &names = _array(keys)->_values;
    // Equal keys need not have the same address.
    names[2] = SQString::CreateUninterned(vm->_sharedstate,3);
    std::memcpy(_string(names[2])->_val,"cat",3);
    auto *map = _table(totals);
    for(int i : {0,1,3}) *map->GetRawSlot(names[i]) = SQInteger(1);
    CHECK(vm->EnterFrame(0,keysFn->_stacksize,false));
    vm->ci->_closure = tally;
    s = vm->_stack._vals;
    s[0] = vm->_roottable; s[1] = keys; s[2] = totals;
    s[3] = SQInteger(23); s[4] = SQInteger(4); s[5] = SQInteger(3); s[6] = SQInteger(2);
    auto keyMiss = [&]() {
        SQInteger next = keyLoop.header;
        CHECK(count(s,&next,_closure(tally)) == SQ_JIT_NATIVE_GUARD_FAILED);
        CHECK(next == keyLoop.header && _integer(s[5]) == 3 && _integer(s[6]) == 2);
        CHECK(_integer(*map->GetRawSlot(names[0])) == 1 && _integer(*map->GetRawSlot(names[1])) == 1);
    };
    map->Remove(names[3]); keyMiss();
    map->NewSlot(names[3],SQObjectPtr(SQFloat(1.25))); keyMiss();
    *map->GetRawSlot(names[3]) = SQInteger(1);
    auto key = names[3]; names[3] = SQInteger(1); keyMiss(); names[3] = key;
    s[2] = rows; keyMiss(); s[2] = totals;
    s[3] = SQInteger(3); keyMiss(); s[3] = SQInteger(23);
    auto *ss = vm->_sharedstate;
    auto *len = _table(ss->_string_default_delegate)->GetRawSlot(ss->_array_len_key);
    SQObjectPtr saved = *len;
    *len = sweep; keyMiss(); *len = saved;
    SQInteger next = keyLoop.header;
    CHECK(count(s,&next,_closure(tally)) == SQ_JIT_NATIVE_RETURNED);
    SQInteger expected[] = {1,1,1,1}, sum = 3;
    for(int i = 2; i < 23; ++i) {
        int k = i % 4 == 2 ? 0 : i % 4;
        expected[k] += 3;
        sum += expected[k] * (k == 3 ? 4 : 3);
    }
    CHECK(next == keyLoop.exit && _integer(s[5]) == sum && _integer(s[6]) == 23);
    CHECK(_integer(s[7]) == 22 && _integer(vm->temp_reg) == 65535);
    CHECK(sq_type(s[10]) == OT_STRING && _string(s[10]) == _string(names[2]));
    for(int i : {0,1,3}) CHECK(_integer(*map->GetRawSlot(names[i])) == expected[i]);
    vm->LeaveFrame();
}

void check_labels(SQVM *vm)
{
    auto measure = root(vm,"measure_rows"), items = root(vm,"labels");
    auto *p = _closure(measure)->_function;
    SQJitObservation stats{};
    if(!sqjit_observe_proto(p,stats) || !stats.loop.successes || !p->_jit ||
       !p->_jit->_first_loop.code || p->_stacksize != 7) {
        CHECK(false);
        return;
    }
    auto &loop = p->_jit->_first_loop;
    auto fn = (SQJitNativeLoopFn)loop.code.Entry();
    SQJitExecutionScope scope(sqjit_context(vm->_sharedstate),vm);
    CHECK(vm->EnterFrame(0,p->_stacksize,false));
    vm->ci->_closure = measure;
    auto *s = vm->_stack._vals;
    s[0] = vm->_roottable; s[1] = items; s[2] = SQInteger(256);
    s[3] = SQInteger(0); s[4] = SQInteger(0);
    auto &rows = _array(items)->_values;
    // Check both sides of every decimal boundary and each bit width.
    std::vector<SQInteger> cases = {0, std::numeric_limits<SQInteger>::min(),
                                      std::numeric_limits<SQInteger>::max()};
    SQInteger power = 1;
    for(int k = 0; k < 19; ++k) {
        for(int d : {-1,0,1}) {
            cases.push_back(power+d);
            cases.push_back(-power-d);
        }
        if(k < 18) power *= 10;
    }
    for(int k = 0; k < 63; ++k) {
        cases.push_back(SQInteger(1) << k);
        cases.push_back(-(SQInteger(1) << k));
    }
    std::vector<SQInteger> expected;
    SQInteger sum = 0;
    for(int k = 0; k < 256; ++k) {
        auto &row = rows[k];
        auto serial = cases[k % cases.size()];
        auto *prefix = SQString::Create(vm->_sharedstate,k % 2 ? "id" : "");
        _instance(row)->_values[0] = prefix;
        _instance(row)->_values[1] = serial;
        _instance(row)->_values[2] = SQInteger(-1);
        auto width = SQInteger(std::to_string(serial).size()) + prefix->_len + 1;
        expected.push_back(width);
        sum += 2 * width - 1;
    }
    auto miss = [&]() {
        SQInteger next = loop.header;
        CHECK(fn(s,&next,_closure(measure)) == SQ_JIT_NATIVE_GUARD_FAILED);
        CHECK(next == loop.header && _integer(s[3]) == 0 && _integer(s[4]) == 0);
        for(int k = 0; k < 256; ++k) CHECK(field(rows[k],2) == -1);
    };
    auto &last = _instance(rows[255])->_values[0];
    SQObjectPtr savedText = last;
    last.Null(); miss(); last = savedText;
    auto *ss = vm->_sharedstate;
    SQObjectPtr key(SQString::Create(ss,"tostring"));
    auto *format = _table(ss->_number_default_delegate)->GetRawSlot(key);
    SQObjectPtr saved = *format;
    *format = measure; miss(); *format = saved;
    // A previous label can be the last string owner in the VM scratch slot.
    for(bool interned : {false, true}) {
        s[3] = s[4] = SQInteger(0);
        for(int k = 0; k < 256; ++k) _instance(rows[k])->_values[2] = SQInteger(-1);
        vm->temp_reg = interned ? SQString::Create(ss,"previous formatted label") : SQString::CreateUninterned(ss,1);
        if(!interned) _string(vm->temp_reg)->_val[0] = 'x';
        {
            SQObjectPtr observer(_string(vm->temp_reg)->GetWeakRef(OT_STRING));
            miss();
            CHECK(sq_type(_weakref(observer)->_obj) == OT_STRING);
        }
        SQInteger next = loop.header;
        CHECK(fn(s,&next,_closure(measure)) == SQ_JIT_NATIVE_RETURNED);
        CHECK(next == loop.exit && _integer(s[3]) == sum && _integer(s[4]) == 256);
        for(int k = 0; k < 256; ++k) CHECK(field(rows[k],2) == expected[k]);
    }
    vm->LeaveFrame();
}

void check_float_arrays(SQVM *vm)
{
    auto meters = root(vm,"read_meters"), samples = root(vm,"read_samples");
    auto pool = root(vm,"meter_pool"), stream = root(vm,"data_stream");
    auto *mp = _closure(meters)->_function;
    auto *sp = _closure(samples)->_function;
    SQJitObservation stats{};
    for(auto *p : {mp, sp}) {
        if(!sqjit_observe_proto(p,stats) || !stats.loop.successes || !p->_jit || !p->_jit->_first_loop.code) {
            CHECK(false);
            return;
        }
    }
    if(mp->_stacksize != 8 || sp->_stacksize != 10) { CHECK(false); return; }
    SQJitExecutionScope scope(sqjit_context(vm->_sharedstate),vm);
    auto &loop = mp->_jit->_first_loop;
    auto fn = (SQJitNativeLoopFn)loop.code.Entry();
    CHECK(vm->EnterFrame(0,mp->_stacksize,false));
    vm->ci->_closure = meters;
    auto *s = vm->_stack._vals;
    s[0] = vm->_roottable; s[1] = pool; s[2] = SQInteger(9);
    s[3] = SQFloat(1.25); s[4] = SQInteger(3);
    auto *array = _array(pool);
    SQObjectPtr x = array->_values[0], y = array->_values[1];
    auto &left = _instance(x)->_values[0];
    auto &right = _instance(y)->_values[0];
    left = SQFloat(2); right = SQFloat(-3);
    auto miss = [&]() {
        SQInteger next = loop.header;
        CHECK(fn(s,&next,_closure(meters)) == SQ_JIT_NATIVE_GUARD_FAILED);
        CHECK(next == loop.header && _integer(s[4]) == 3 && _float(s[3]) == 1.25);
        CHECK(sq_type(left) == OT_FLOAT && _float(left) == 2);
    };
    array->Resize(1); miss();
    array->Append(stream); miss();
    array->_values[1] = SQInteger(3); miss();
    array->_values[1] = y;
    right = SQInteger(-3); miss();
    right = SQFloat(-3);
    auto key = SQObjectPtr(SQString::Create(vm->_sharedstate, "tofloat"));
    auto *slot = _table(vm->_sharedstate->_number_default_delegate)->GetRawSlot(key);
    if(slot) {
        SQObjectPtr old = *slot;
        *slot = samples; miss(); *slot = old;
    } else CHECK(false);
    // Aliasing the two cells preserves every read after a write.
    array->_values[1] = x;
    SQInteger next = loop.header;
    CHECK(fn(s,&next,_closure(meters)) == SQ_JIT_NATIVE_RETURNED);
    SQFloat total = 1.25, current = 2.0;
    for(int i = 3; i < 9; ++i) { current += i * 0.25; total += current; }
    CHECK(next == loop.exit && _integer(s[4]) == 9 && sq_type(s[3]) == OT_FLOAT && _float(s[3]) == total);
    CHECK(_float(left) == current && _float(right) == -3);
    array->_values[1] = y;
    vm->LeaveFrame();

    auto &read = sp->_jit->_first_loop;
    fn = (SQJitNativeLoopFn)read.code.Entry();
    auto *values = _array(_instance(stream)->_values[0]);
    values->Resize(4);
    for(int early : {0, 1}) {
        CHECK(vm->EnterFrame(0,sp->_stacksize,false));
        vm->ci->_closure = samples;
        s = vm->_stack._vals;
        _instance(stream)->_values[1] = SQInteger(0);
        s[0] = vm->_roottable; s[1] = stream; s[2] = SQInteger(early); s[3] = SQInteger(6);
        s[4] = SQFloat(0.125); s[5] = SQInteger(2);
        next = read.header;
        CHECK(fn(s,&next,_closure(samples)) == (early ? SQ_JIT_NATIVE_ERROR : SQ_JIT_NATIVE_SIDE_EXIT));
        CHECK(_integer(s[5]) == 4 && sq_type(s[4]) == OT_FLOAT && _float(s[4]) == 6.125);
        CHECK(field(stream,1) == 2 + early);
        if(early) {
            CHECK(sq_type(vm->_lasterror) == OT_STRING && std::strstr(_stringval(vm->_lasterror), "4"));
            vm->_lasterror.Null();
        } else CHECK(next == read.header);
        vm->LeaveFrame();
    }
}

void check_graph(SQVM *vm)
{
    auto drive = root(vm,"swap_tokens"), obj = root(vm,"shuffler");
    auto *p = _closure(drive)->_function;
    SQJitObservation stats{};
    if(!sqjit_observe_proto(p,stats) || !stats.loop.successes || !p->_jit ||
       !p->_jit->_first_loop.code || p->_stacksize != 8) {
        CHECK(false);
        return;
    }
    auto &loop = p->_jit->_first_loop;
    auto fn = (SQJitNativeLoopFn)loop.code.Entry();
    auto *v = _instance(obj)->_values;
    SQObjectPtr first = v[0], second = v[1];
    CHECK(field(first,0) == 3 && field(second,0) == 11);
    auto firstRefs = _instance(first)->_uiRef, secondRefs = _instance(second)->_uiRef;
    SQJitExecutionScope scope(sqjit_context(vm->_sharedstate),vm);
    CHECK(vm->EnterFrame(0,p->_stacksize,false));
    vm->ci->_closure = drive;
    auto *s = vm->_stack._vals;
    auto reset = [&]() {
        v[0] = first; v[1] = second;
        v[2] = SQInteger(-1); v[3] = SQInteger(-1);
        v[4] = SQInteger(0); v[5] = SQInteger(-1);
        s[0] = vm->_roottable; s[1] = obj; s[2] = SQInteger(7);
        s[3] = SQInteger(19); s[4] = SQInteger(2);
        vm->temp_reg = SQInteger(99);
        return loop.header;
    };
    // A weak observer must see ordinary lifetime transitions.
    auto next = reset();
    {
        SQObjectPtr observer(_instance(second)->GetWeakRef(OT_INSTANCE));
        CHECK(fn(s,&next,_closure(drive)) == SQ_JIT_NATIVE_GUARD_FAILED);
        CHECK(next == loop.header && field(obj,4) == 0 && _integer(vm->temp_reg) == 99);
    }
    // An otherwise valid graph may have grown beyond the traversal budget
    // since compilation. Reject it before writing any fields or registers.
    {
        std::vector<SQObjectPtr> chain;
        chain.reserve(4096);
        SQInstance *tail = _instance(second);
        for(int i = 0; i < 4096; ++i) {
            chain.emplace_back(tail->_class->CreateInstance());
            tail->_values[1] = chain.back();
            tail = _instance(chain.back());
        }
        CHECK(fn(s,&next,_closure(drive)) == SQ_JIT_NATIVE_GUARD_FAILED);
        CHECK(next == loop.header && field(obj,4) == 0 && _integer(s[4]) == 2);
        CHECK(_instance(v[0]) == _instance(first) && _instance(v[1]) == _instance(second));
        _instance(second)->_values[1].Null();
        for(auto &token : chain) _instance(token)->_values[1].Null();
    }
    // Fail on the second trip before the swap. The first trip must stay
    // committed, including the identity of both children.
    v[2] = SQInteger(3);
    CHECK(fn(s,&next,_closure(drive)) == SQ_JIT_NATIVE_SIDE_EXIT);
    CHECK(next == loop.header && _integer(s[3]) == 36 && _integer(s[4]) == 3);
    CHECK(field(obj,4) == 1 && _instance(v[0]) == _instance(second) && _instance(v[1]) == _instance(first));
    // The same failure after a swap must throw without replaying it.
    next = reset();
    v[3] = SQInteger(3);
    CHECK(fn(s,&next,_closure(drive)) == SQ_JIT_NATIVE_ERROR);
    CHECK(sq_type(vm->_lasterror) == OT_STRING && std::strstr(_stringval(vm->_lasterror), "value"));
    CHECK(_integer(s[3]) == 36 && _integer(s[4]) == 3 && field(obj,4) == 2);
    CHECK(_instance(v[0]) == _instance(first) && _instance(v[1]) == _instance(second));
    vm->_lasterror.Null();
    for(bool fail : {false,true}) {
        next = reset();
        s[2] = SQInteger(3);
        v[5] = SQInteger(2);
        if(fail) v[3] = SQInteger(2);
        CHECK(fn(s,&next,_closure(drive)) == (fail ? SQ_JIT_NATIVE_ERROR : SQ_JIT_NATIVE_RETURNED));
        CHECK(field(obj,4) == 1 && _instance(v[0]) == _instance(second) && _instance(v[1]) == _instance(second));
        CHECK(_instance(first)->_uiRef == firstRefs - 1 && _instance(second)->_uiRef == secondRefs + 1);
        if(!fail) CHECK(next == loop.exit && _integer(s[3]) == 36 && _integer(s[4]) == 3);
        vm->_lasterror.Null();
    }
    reset();
    CHECK(_instance(first)->_uiRef == firstRefs && _instance(second)->_uiRef == secondRefs);
    vm->LeaveFrame();
}

void check_links(SQVM *vm)
{
    auto drive = root(vm,"drive_links"), sum = root(vm,"sum_links"), setup = root(vm,"setup_links");
    auto left = root(vm,"leftLink"), right = root(vm,"rightLink"), other = root(vm,"otherLeaf");
    auto *p = _closure(drive)->_function;
    auto *read = _closure(sum)->_function;
    SQJitObservation stats{};
    // Indexed closures sharing one prototype cannot be published as
    // the fixed method closure sampled when the loop was compiled.
    for(auto *name : {"last_handler", "sum_handlers"}) {
        auto callback = root(vm,name);
        CHECK(sqjit_observe_proto(_closure(callback)->_function,stats));
        CHECK(stats.loop_compile_attempts > 0 && !stats.loop.successes);
    }
    // The first header only runs twice per call. The second one must
    // stay installed across calls even after the backedge threshold.
    CHECK(sqjit_observe_proto(_closure(setup)->_function,stats));
    CHECK(stats.loop.successes == 2 && stats.compile_attempts == 0);
    if(!sqjit_observe_proto(p,stats) || !stats.loop.successes || !p->_jit ||
       !p->_jit->_first_loop.code || p->_stacksize != 10 ||
       !sqjit_observe_proto(read,stats) || !stats.loop.successes || !read->_jit ||
       !read->_jit->_first_loop.code || read->_stacksize != 8) {
        CHECK(false);
        return;
    }
    SQJitExecutionScope scope(sqjit_context(vm->_sharedstate),vm);
    auto &a = _instance(left)->_values[0];
    auto &b = _instance(right)->_values[0];
    SQObjectPtr original = b;
    _instance(a)->_values[0] = SQInteger(11);
    _instance(b)->_values[0] = SQInteger(23);
    auto &loop = p->_jit->_first_loop;
    auto fn = (SQJitNativeLoopFn)loop.code.Entry();
    CHECK(vm->EnterFrame(0,p->_stacksize,false));
    vm->ci->_closure = drive;
    auto *s = vm->_stack._vals;
    s[0] = vm->_roottable; s[1] = left; s[2] = right;
    s[3] = SQInteger(12); s[4] = SQInteger(19); s[5] = SQInteger(3);
    vm->temp_reg = SQInteger(31);
    // A late miss on the second child must precede even the first write.
    auto miss = [&]() {
        SQInteger next = loop.header;
        CHECK(fn(s,&next,_closure(drive)) == SQ_JIT_NATIVE_GUARD_FAILED);
        CHECK(next == loop.header && _integer(s[4]) == 19 && _integer(s[5]) == 3);
        CHECK(field(a,0) == 11 && sq_type(s[9]) == OT_NULL);
        CHECK(sq_type(vm->temp_reg) == OT_INTEGER && _integer(vm->temp_reg) == 31);
    };
    b.Null(); miss();
    b = other; miss();
    b = original;
    _instance(b)->_values[0] = SQFloat(23); miss();
    _instance(b)->_values[0] = SQInteger(23);
    auto &inc = _instance(a)->_class->_methods[0].val;
    SQObjectPtr saved = inc;
    inc = _instance(other)->_class->_methods[0].val; miss(); inc = saved;
    // The first call prepares left.update. An unrelated class owning
    // its cache could be destroyed when the method is rebound.
    SQMemberCache *site = nullptr;
    for(SQInteger ip = loop.header; ip < loop.exit && !site; ++ip)
        if(p->_instructions[ip].op == _OP_PREPCALLK)
            site = p->MemberCacheAt(ip);
    if(!site) {
        CHECK(false);
        vm->LeaveFrame();
        return;
    }
    auto *foreign = _instance(other)->_class;
    auto *old = _instance(a)->_class;
    auto *target = _instance(left)->_class;
    site->SetOwner(foreign);
    site->_kind = SQ_MEMBER_CACHE_INSTANCE_METHOD;
    site->_index = 0;
    miss();
    CHECK(sq_type(site->_owner) == OT_CLASS && _class(site->_owner) == foreign);
    // Both classes below are held by checked live instances. A separate
    // late miss must leave the cache intact until all checks have passed.
    site->SetOwner(old);
    auto refs = old->_uiRef;
    s[p->_stacksize] = SQInteger(11);
    miss();
    CHECK(sq_type(site->_owner) == OT_CLASS && _class(site->_owner) == old && old->_uiRef == refs);
    s[p->_stacksize].Null();
    b = a;
    SQInteger next = loop.header, expected = 19, value = 11;
    for(SQInteger i = 3; i < 12; ++i) {
        value += i + ((i >> 1) & 7);
        expected += 2 * value;
    }
    CHECK(fn(s,&next,_closure(drive)) == SQ_JIT_NATIVE_RETURNED);
    CHECK(next == loop.exit && _integer(s[4]) == expected && _integer(s[5]) == 12);
    CHECK(field(a,0) == value && field(original,0) == 23);
    CHECK(sq_type(site->_owner) == OT_CLASS && _class(site->_owner) == target);
    CHECK(site->_kind == SQ_MEMBER_CACHE_INSTANCE_METHOD && site->_index == 1);
    CHECK(old->_uiRef + 1 == refs);
    CHECK(sq_type(s[9]) == OT_CLOSURE && _closure(s[9]) == _closure(inc));
    CHECK(sq_type(vm->temp_reg) == OT_BOOL && !_integer(vm->temp_reg));
    vm->LeaveFrame();

    // Reload both the child pointer and its read-only scalar on each entry.
    auto &readLoop = read->_jit->_first_loop;
    auto readFn = (SQJitNativeLoopFn)readLoop.code.Entry();
    for(SQInteger seed : {9, -7, 35}) {
        if(seed == -7) b = original;
        _instance(b)->_values[0] = seed;
        CHECK(vm->EnterFrame(0,read->_stacksize,false));
        vm->ci->_closure = sum;
        s = vm->_stack._vals;
        s[0] = vm->_roottable; s[1] = right; s[2] = SQInteger(8);
        s[3] = SQInteger(11); s[4] = SQInteger(3);
        next = readLoop.header;
        CHECK(readFn(s,&next,_closure(sum)) == SQ_JIT_NATIVE_RETURNED);
        CHECK(next == readLoop.exit && _integer(s[3]) == 11 + 5 * seed + 25 && _integer(s[4]) == 8);
        CHECK(field(b,0) == seed);
        vm->LeaveFrame();
    }
}

void check_rates(SQVM *vm)
{
    auto apply = root(vm,"apply_rates"), plan = root(vm,"ratePlan");
    auto *p = _closure(apply)->_function;
    auto &rule = _instance(plan)->_values[0];
    auto *cls = _instance(rule)->_class;
    auto *pick = _closure(cls->_methods[0].val)->_function;
    SQMemberCache *high = nullptr;
    for(SQInteger pc = 0; pc < pick->_ninstructions; ++pc) {
        if(pick->_instructions[pc].op != _OP_GETK) continue;
        auto *site = pick->MemberCacheAt(pc);
        if(site && site->_kind == SQ_MEMBER_CACHE_INSTANCE_FIELD && site->_index == 3)
            high = site;
    }
    if(!high || !p->_jit || !p->_jit->_first_loop.code) {
        CHECK(false);
        return;
    }
    SQJitExecutionScope scope(sqjit_context(vm->_sharedstate),vm);
    auto &loop = p->_jit->_first_loop;
    auto fn = (SQJitNativeLoopFn)loop.code.Entry();
    auto *values = _instance(rule)->_values;
    // Raise the lower limit to make both tests true for several inputs. The
    // first matching return must still win. Resume partway through a loop.
    for(SQInteger lower : {-3, 9, -16, 15}) {
        values[0] = lower;
        values[2] = SQInteger(41 + lower);
        CHECK(vm->EnterFrame(0,p->_stacksize,false));
        vm->ci->_closure = apply;
        auto *s = vm->_stack._vals;
        s[0] = vm->_roottable; s[1] = plan; s[2] = SQInteger(47);
        s[3] = SQInteger(31); s[4] = SQInteger(5);
        vm->temp_reg = SQInteger(29);
        SQInteger next = loop.header;
        auto miss = [&]() {
            CHECK(fn(s,&next,_closure(apply)) == SQ_JIT_NATIVE_GUARD_FAILED);
            CHECK(next == loop.header && _integer(s[3]) == 31 && _integer(s[4]) == 5);
            CHECK(sq_type(vm->temp_reg) == OT_INTEGER && _integer(vm->temp_reg) == 29);
        };
        // Even if every input takes the first arm, speculative field
        // reads must be safe and may never populate a cold cache.
        values[3] = SQFloat(-23);
        miss();
        values[3] = SQInteger(-23);
        high->Clear();
        miss();
        CHECK(sq_type(high->_owner) == OT_NULL && high->_kind == SQ_MEMBER_CACHE_EMPTY);
        high->SetOwner(cls);
        high->_kind = SQ_MEMBER_CACHE_INSTANCE_FIELD;
        high->_index = 2;
        miss();
        CHECK(high->_index == 2);
        high->_index = 3;
        SQInteger expected = 31;
        for(SQInteger i = 5; i < 47; ++i) {
            SQInteger x = ((i * 13) & 31) - 16;
            expected += (x <= lower ? 41 + lower : x >= 7 ? -23 : x) + 6;
        }
        CHECK(fn(s,&next,_closure(apply)) == SQ_JIT_NATIVE_RETURNED);
        CHECK(next == loop.exit && _integer(s[3]) == expected && _integer(s[4]) == 47);
        vm->LeaveFrame();
    }
}
}

int main()
{
    std::ifstream file("test/cpp/record_loop.nut");
    if(!file) return 1;
    std::ostringstream source;
    source << file.rdbuf() << "\nread_meters(meter_pool,64)\nread_samples(data_stream,0,64)\n"
           << "return apply_rates(ratePlan,127) + run_windows() + run_tables() + run_labels() + run_links() + swap_tokens(shuffler,64)\n";
    SQInteger result[2] = {};
    for(int enabled = 0; enabled <= 1; ++enabled) {
        auto *vm = sq_open(256);
        auto &ctx = sqjit_context(vm->_sharedstate);
        ctx.enabled = enabled != 0;
        ctx.threshold = 16;
        sqjit_observe_enable(vm);
        bool ok = script(vm,source.str(),result[enabled]);
        CHECK(ok);
        if(ok && enabled) {
            check_call_window(vm);
#if SQJIT_HAS_EXTERNAL_NATIVE || SQJIT_HAS_X64_NATIVE
            check_key_choices(vm);
#endif
#if SQJIT_HAS_EXTERNAL_NATIVE
            check_record_inputs(vm);
            check_cyclic_index(vm);
#endif
            check_entries(vm);
            check_tables(vm);
            check_labels(vm);
            check_links(vm);
            check_rates(vm);
            check_graph(vm);
            check_float_arrays(vm);
        }
        check_array_receiver(vm, enabled != 0);
        check_constructor_shadow(vm, enabled != 0);
        sq_close(vm);
    }
    CHECK(result[0] == result[1]);
    return failures ? 1 : 0;
}
