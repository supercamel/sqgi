#include "sqpcheader.h"
#include "sqvm.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "jit/sqjit_context.h"
#include "jit/sqjit_observe.h"
#include <cstdio>
#include <limits>

namespace {
using Int = SQInteger;
using Bits = SQUnsignedInteger;
const Int minimum = std::numeric_limits<Int>::min();
const Int maximum = std::numeric_limits<Int>::max();

struct Operation {
    const SQChar *source;
    Bits (*expected)(Int, Int);
    bool division;
};

const Operation operations[] = {
    {_SC("return function(x,y) { return x+y }"), [](Int x, Int y) { return Bits(x) + Bits(y); }, false},
    {_SC("return function(x,y) { return x-y }"), [](Int x, Int y) { return Bits(x) - Bits(y); }, false},
    {_SC("return function(x,y) { return x*y }"), [](Int x, Int y) { return Bits(x) * Bits(y); }, false},
    {_SC("return function(x,y) { return x/y }"), [](Int x, Int y) { return Bits(x / y); }, true},
    {_SC("return function(x,y) { return x%y }"), [](Int x, Int y) { return Bits(x % y); }, true},
    {_SC("return function(x,y) { return x<<y }"), [](Int x, Int y) { return Bits(x) << (Bits(y) & 63); }, false},
    {_SC("return function(x,y) { return x>>>y }"), [](Int x, Int y) { return Bits(x) >> (Bits(y) & 63); }, false},
    {_SC("return function(x,y) { return x>>y }"), [](Int x, Int y) {
        unsigned shift = Bits(y) & 63;
        return x < 0 ? ~(~Bits(x) >> shift) : Bits(x) >> shift;
    }, false},
};

bool call(SQVM *vm, const Operation &op, Int x, Int y)
{
    sq_pushroottable(vm);
    sq_pushinteger(vm, x);
    sq_pushinteger(vm, y);
    Int value = 0;
    if(SQ_FAILED(sq_call(vm, 3, SQTrue, SQTrue)) || sq_gettype(vm, -1) != OT_INTEGER ||
       SQ_FAILED(sq_getinteger(vm, -1, &value)) || Bits(value) != op.expected(x, y)) {
        scprintf(_SC("Failed %s for %lld and %lld\n"), op.source, (long long)x, (long long)y);
        return false;
    }
    sq_pop(vm, 1);
    return true;
}

bool exercise(SQVM *vm, const Operation &op, bool native)
{
    if(SQ_FAILED(sq_compilebuffer(vm, op.source, scstrlen(op.source), _SC("arithmetic"), SQTrue))) return false;
    sq_pushroottable(vm);
    if(SQ_FAILED(sq_call(vm, 1, SQTrue, SQTrue))) return false;
    HSQOBJECT object;
    sq_getstackobj(vm, -1, &object);
    auto *proto = _closure(object)->_function;
    for(int i = 0; i < 12; ++i)
        if(!call(vm, op, 9, 2)) return false;

    SQJitObservation before{}, after{};
    sqjit_observe_proto(proto, before);
    Int calls = 0;
    for(Int x : {minimum, minimum + 1, Int(-73), Int(-1), Int(0), Int(1), maximum})
        for(Int y : {minimum, Int(-65), Int(-1), Int(0), Int(1), Int(2), Int(63), Int(64), Int(65), maximum}) {
            // Exceptional pairs are checked separately, including VM errors and committed writes.
            if(op.division && (y == 0 || (x == minimum && y == -1))) continue;
            if(!call(vm, op, x, y)) return false;
            ++calls;
        }
    sqjit_observe_proto(proto, after);
    const Int completed = after.frame.successes - before.frame.successes + after.direct.successes - before.direct.successes;
    if(native && after.compilation.backend != SQ_JIT_BACKEND_LLVM) {
        scprintf(_SC("Expected LLVM compilation for %s\n"), op.source);
        return false;
    }
    if(completed != (native ? calls : 0)) {
        scprintf(_SC("Unexpected native execution count for %s: %lld of %lld\n"),
                 op.source, (long long)completed, (long long)calls);
        return false;
    }
    sq_settop(vm, 0);
    return true;
}
}

int main()
{
    for(bool native : {false, true}) {
        SQVM *vm = sq_open(64);
        auto &ctx = sqjit_context(vm->_sharedstate);
        ctx.enabled = native;
        ctx.threshold = 2;
        sqjit_observe_enable(vm);
        bool ok = true;
        for(const auto &op : operations)
            if(!exercise(vm, op, native)) { ok = false; break; }
        sq_close(vm);
        if(!ok) return 1;
    }
    return 0;
}
