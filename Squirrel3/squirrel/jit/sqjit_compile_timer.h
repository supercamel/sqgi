#ifndef SQJIT_COMPILE_TIMER_H
#define SQJIT_COMPILE_TIMER_H
#include "sqjit_context.h"
#include <chrono>

// Count synchronous compilation attempts, including rejected plans. Keep
// clock reads out of normal execution and stop before running generated code.
struct SQJitCompileTimer {
    using Clock = std::chrono::steady_clock;
    SQJitCompileTiming *timing;
    Clock::time_point start;
    SQJitCompileTimer(SQJitContext &ctx, SQJitCompileTiming &counter)
        : timing(ctx.trace_compile || ctx.collect_stats ? &counter : nullptr)
    {
        if(timing) start = Clock::now();
    }
    ~SQJitCompileTimer()
    {
        if(!timing) return;
        ++timing->attempts;
        timing->ns += std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    }
};
#endif
