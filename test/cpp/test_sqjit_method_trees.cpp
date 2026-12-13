// Run the same Squirrel call sites in fresh VMs. Check every return and state
// observation, then independently check which entry methods executed natively.
#include "sqpcheader.h"
#include "sqvm.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqstring.h"
#include "jit/sqjit_context.h"
#include "jit/sqjit_observe.h"
#include "jit/sqjit_platform.h"
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {
// Leave room for guard backoff and a second path before measuring recovery.
constexpr int Span = 256;
constexpr int Phases = 3;
constexpr int Steady = 32;
const char *const CaseIds[] = {
    "N01", "N02", "N03", "N04", "N05",
    "T01", "T02", "T03", "T04", "T05", "T06",
    "S01", "S02", "S03", "S04", "S05", "S06",
    "L01", "L02", "L03", "L04", "L05", "L06", "I01"
};

struct Case {
    std::string name;
    std::vector<SQObject> values; // Only scalar snapshots survive the VM.
    int steps = 0;
    int width = 0;
    int hits[Phases] = {};
    SQInteger direct = 0;
    SQInteger frame = 0;
    bool compiled = false;
    SQInteger guards = 0;
    bool transition = false;
};
using Results = std::map<std::string, Case>;

struct Run {
    const char *mode;
    const Results *reference;
    bool observe;
    Results cases;
};

bool equal(const SQObject &a, const SQObject &b)
{
    return sq_type(a) == sq_type(b) && _rawval(a) == _rawval(b);
}

std::string describe(const SQObject &o)
{
    std::ostringstream s;
    s.precision(17);
    if(sq_type(o) == OT_FLOAT) s << "float " << _float(o);
    else if(sq_type(o) == OT_INTEGER) s << "integer " << _integer(o);
    else if(sq_type(o) == OT_BOOL) s << (_integer(o) ? "true" : "false");
    else s << "unexpected type " << sq_type(o);
    return s.str();
}

// checkpoint(Class.method, step, actual, expected, ...). Keep the formulas
// outside the method under test and use exact, binary-representable inputs.
SQInteger checkpoint(HSQUIRRELVM vm)
{
    auto &run = *static_cast<Run *>(sq_getforeignptr(vm));
    const int top = (int)sq_gettop(vm);
    if(top < 5 || top % 2 != 1 || sq_gettype(vm, 2) != OT_CLOSURE || sq_gettype(vm, 3) != OT_INTEGER)
        return sq_throwerror(vm, "invalid checkpoint");
    auto *proto = _closure(stack_get(vm, 2))->_function;
    if(sq_type(proto->_name) != OT_STRING) return sq_throwerror(vm, "unnamed method");
    const std::string name = _stringval(proto->_name);
    const std::string id = name.substr(0, 3);
    Case &c = run.cases[id];
    const int width = (top - 3) / 2;
    if(!c.steps) { c.name = name; c.width = width; }
    if(c.name != name || c.width != width || c.steps != _integer(stack_get(vm, 3)) || c.steps >= Phases * Span)
        return sq_throwerror(vm, "duplicate or out-of-order checkpoint");
    const Case *ref = nullptr;
    if(run.reference) {
        auto it = run.reference->find(id);
        if(it == run.reference->end() || it->second.name != name || it->second.width != width)
            return sq_throwerror(vm, "unexpected method");
        ref = &it->second;
    }
    for(int k = 4; k <= top; k += 2) {
        const auto &actual = stack_get(vm, k);
        const auto &expected = stack_get(vm, k + 1);
        const int pair = (k - 4) / 2;
        const auto &baseline = ref ? ref->values[c.steps * width + pair] : expected;
        if((!sq_isnumeric(actual) && sq_type(actual) != OT_BOOL) ||
           !equal(actual, expected) || !equal(actual, baseline)) {
            printf("FAIL %s %s step %d pair %d: got %s, expected %s, reference %s\n",
                   run.mode, name.c_str(), c.steps, pair + 1, describe(actual).c_str(),
                   describe(expected).c_str(), describe(baseline).c_str());
            return sq_throwerror(vm, "incorrect result or interpreter mismatch");
        }
        if(!ref) c.values.push_back(actual);
    }
    if(run.observe) {
        SQJitObservation stats{};
        sqjit_observe_proto(proto, stats);
        auto *entry = proto->_jit ? proto->_jit->_entry : nullptr;
        c.compiled = entry != nullptr;
        // A successful helper or a single warmup hit must not mask fallback.
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
        bool hit = entry && entry->_method_trace && stats.direct.successes == c.direct + 1;
        if(c.steps == Span) c.transition = stats.direct.guard_failures > c.guards;
#else
        bool hit = stats.direct.successes + stats.frame.successes == c.direct + c.frame + 1;
#endif
        if(c.steps % Span >= Span - Steady && hit) ++c.hits[c.steps / Span];
        c.guards = stats.direct.guard_failures;
        c.direct = stats.direct.successes;
        c.frame = stats.frame.successes;
    }
    ++c.steps;
    return 0;
}

bool execute(const std::string &source, Run &run)
{
    SQVM *vm = sq_open(2048);
    auto &ctx = sqjit_context(vm->_sharedstate);
    ctx.enabled = run.reference != nullptr;
    ctx.threshold = 1;
    ctx.collect_stats = false;
    if(run.observe) sqjit_observe_enable(vm);
    sq_setforeignptr(vm, &run);
    sq_pushroottable(vm);
    sq_pushstring(vm, "checkpoint", -1);
    sq_newclosure(vm, checkpoint, 0);
    sq_newslot(vm, -3, SQFalse);
    sq_pop(vm, 1);
    bool ok = SQ_SUCCEEDED(sq_compilebuffer(vm, source.c_str(), source.size(), "method_trees.nut", SQTrue));
    if(ok) {
        sq_pushroottable(vm);
        sq_pushinteger(vm, Span);
        ok = SQ_SUCCEEDED(sq_call(vm, 2, SQFalse, SQTrue));
    }
    if(!ok) {
        sq_getlasterror(vm);
        const SQChar *message = nullptr;
        if(SQ_FAILED(sq_getstring(vm, -1, &message))) message = "script failed";
        printf("FAIL %s: %s\n", run.mode, message);
    }
    sq_close(vm);
    if(!ok) return false;

    for(auto id : CaseIds) {
        const auto &c = run.cases[id];
        if(c.steps != Phases * Span) {
            printf("FAIL %s: incomplete checkpoints for %s\n", run.mode, id);
            ok = false;
        }
        if(!run.observe) continue;
        printf("%-24s direct=%lld frame=%lld guards=%lld steady=%d/%d/%d\n", c.name.c_str(),
               (long long)c.direct, (long long)c.frame, (long long)c.guards, c.hits[0], c.hits[1], c.hits[2]);
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
        // These transitions must actually exercise the guarded replay path.
        if(!c.transition && (strcmp(id, "N05") == 0 || strcmp(id, "S03") == 0 ||
           strcmp(id, "S05") == 0 || strcmp(id, "S06") == 0 || strcmp(id, "I01") == 0)) {
            printf("FAIL %s: missing guard failure at the first transition\n", id);
            ok = false;
        }
#endif
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE || defined(SQJIT_BACKEND_LLVM)
        for(int phase = 0; phase < Phases; ++phase) {
            if(c.hits[phase] != Steady) {
                printf("FAIL %s: %s in phase %d\n", id, c.compiled ? "native execution gap" : "compilation gap", phase);
                ok = false;
            }
        }
#endif
    }
    return ok && run.cases.size() == sizeof(CaseIds) / sizeof(*CaseIds);
}
} // namespace

int main()
{
    std::ifstream file("test/cpp/method_trees.nut");
    if(!file) { puts("FAIL: missing method_trees.nut"); return 1; }
    std::ostringstream buffer;
    buffer << file.rdbuf();
    Run interpreter{"interpreter", nullptr, false, {}};
    Run jit{"JIT", &interpreter.cases, false, {}};
    Run observed{"observed JIT", &interpreter.cases, true, {}};
    const auto source = buffer.str();
    return execute(source, interpreter) && execute(source, jit) && execute(source, observed) ? 0 : 1;
}
