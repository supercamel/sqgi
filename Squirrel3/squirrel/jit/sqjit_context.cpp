#include "sqpcheader.h"
#include "sqstate.h"
#include "sqjit_context.h"
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
#include "sqjit_dispatch.h"
#endif
#include "sqjit_diagnostics.h"
#include <limits>
#include <stdlib.h>
#include <string.h>

static bool truthy(const char *value, bool default_value = false)
{
    return value ? value[0] && value[0] != '0' : default_value;
}

SQJitContext::SQJitContext()
    : enabled(truthy(getenv("SQGI_JIT"), true)), precise_exits(truthy(getenv("SQGI_JIT_PRECISE_EXITS"), true)),
      trace(false), trace_stats(false), trace_compile(false),
      collect_stats(false), threshold(1000), proto_tick(0), loop_tick(0), active_vm(NULL), active_logs(NULL),
      llvm_jit_owner(NULL), llvm_jit_release(NULL), diagnostics(NULL)
{
    const char *value = getenv("SQGI_JIT_TRACE");
    trace_stats = value && strcmp(value, "stats") == 0;
    trace_compile = value && strcmp(value, "compile") == 0;
    trace = truthy(value) && !trace_stats && !trace_compile;
    collect_stats = trace_stats;
    value = getenv("SQGI_JIT_THRESHOLD");
    if(value && *value) {
        SQInteger parsed = (SQInteger)strtoll(value, NULL, 10);
        if(parsed >= 0) threshold = parsed;
    }
}

SQInteger SQJitContext::ScaledThreshold(SQInteger scale) const
{
    const SQInteger limit = std::numeric_limits<SQInteger>::max();
    return threshold > limit / scale ? limit : threshold * scale;
}

SQJitContext::~SQJitContext()
{
    if(llvm_jit_release) llvm_jit_release(llvm_jit_owner);
    llvm_jit_owner = NULL;
    llvm_jit_release = NULL;
    sqjit_diag_dump_stats(*this);
    delete diagnostics;
}

SQJitDiagnostics &SQJitContext::Diagnostics()
{
    if(!diagnostics) diagnostics = new SQJitDiagnostics();
    return *diagnostics;
}

SQJitContext &sqjit_context(SQSharedState *state)
{
    if(!state->_jit_context) state->_jit_context = new SQJitContext();
    return *state->_jit_context;
}

void sqjit_context_release(SQSharedState *state)
{
    delete state->_jit_context;
    state->_jit_context = NULL;
}
