/* Per-shared-state policy and diagnostic storage. */
#ifndef _SQJIT_CONTEXT_H_
#define _SQJIT_CONTEXT_H_
#include "squirrel.h"
#include <cstdint>
struct SQSharedState;
struct SQVM;
struct SQFunctionProto;
struct SQJitDiagnostics;
struct SQJitDiagProtoStats;
struct SQJitDiagLoopStats;
class SQJitWriteLog;
struct SQJitCompileTiming {
    uint64_t attempts = 0, ns = 0;
};
struct SQJitContext {
    SQJitContext();
    ~SQJitContext();
    SQJitDiagnostics &Diagnostics();
    SQJitDiagnostics *ExistingDiagnostics() { return diagnostics; }
    bool enabled;
    bool precise_exits; // Experimental whole-function side-exit compiler.
    bool trace;
    bool trace_stats;
    bool trace_compile;
    bool collect_stats;
    SQInteger threshold;
    SQInteger ScaledThreshold(SQInteger scale) const;
    SQInteger proto_tick;
    SQInteger loop_tick;
    // Borrowed only during a native invocation; nested VM entries restore it.
    // Generated code keeps its three-argument ABI and may inherit this scope.
    SQVM *active_vm;
    // Active journals borrow this chain; pins are not program ownership.
    SQJitWriteLog *active_logs;
    SQJitCompileTiming proto_timing, loop_timing, checked_timing;
    // Optional per-VM shared LLVM LLJIT handle (owned via type-erased release).
    void *llvm_jit_owner;
    void (*llvm_jit_release)(void *);
private:
    SQJitContext(const SQJitContext &) = delete;
    SQJitContext &operator=(const SQJitContext &) = delete;
    SQJitDiagnostics *diagnostics;
};

class SQJitExecutionScope {
public:
    SQJitExecutionScope(SQJitContext &context, SQVM *vm)
        : context(context), previous(context.active_vm) { context.active_vm = vm; }
    ~SQJitExecutionScope() { context.active_vm = previous; }
private:
    SQJitExecutionScope(const SQJitExecutionScope &) = delete;
    SQJitExecutionScope &operator=(const SQJitExecutionScope &) = delete;
    SQJitContext &context;
    SQVM *previous;
};

SQJitContext &sqjit_context(SQSharedState *state);
void sqjit_context_release(SQSharedState *state);
SQJitDiagProtoStats *sqjit_diag_get_proto(SQFunctionProto *proto);
SQJitDiagLoopStats *sqjit_diag_get_loop(SQFunctionProto *proto, SQInteger header_ip);
void sqjit_diag_forget_proto(SQFunctionProto *proto);
void sqjit_diag_dump_stats(SQJitContext &ctx);
#endif
