/*  see copyright notice in squirrel.h */
#ifndef _SQJIT_H_
#define _SQJIT_H_

#include "sqopcodes.h"
#include "sqjit_code.h"
#include <vector>

struct SQJitNative;
struct SQJitFeedback;

struct SQVM;
struct SQFunctionProto;
struct SQObjectPtr;
struct SQClosure;

enum SQJitEligibility {
    SQ_JIT_UNKNOWN = 0,
    SQ_JIT_NEVER = 1,
    SQ_JIT_NATIVE_CANDIDATE = 2
};

enum SQJitExecResult {
    SQ_JIT_EXEC_NOT_EXECUTED = 0,
    SQ_JIT_EXEC_FRAME_RETURNED = 1,
    SQ_JIT_EXEC_ROOT_RETURNED = 2,
    SQ_JIT_EXEC_ERROR = 3,
    SQ_JIT_EXEC_RESUMED = 4
};

struct SQJitProto {
    SQJitProto();
    ~SQJitProto();
    SQJitProto(const SQJitProto &) = delete;
    SQJitProto &operator=(const SQJitProto &) = delete;
    SQJitNative *_entry;
    SQJitCode _loop_code;
    // Once installed, both mappings live until the prototype dies. A nested
    // activation can keep executing either mapping while the other is compiled.
    SQJitCode _loop_alternate_code;
    bool _loop_alternate_attempted, _loop_has_succeeded, _loop_prefer_alternate;
    SQInteger _loop_header_ip;
    SQInteger _loop_exit_ip;
    SQInteger _loop_hot_count;
    SQInteger _loop_fail_count;
    SQInteger _loop_guard_fail_count;
    SQInteger _loop_guard_backoff_until;
    SQInteger _loop_guard_backoff_delay;
    // Bytecode is immutable: rejected regions must not be rediscovered when
    // a branch-heavy function exceeds a small eviction cache. One bit per IP.
    std::vector<unsigned char> _loop_rejected;
    bool _loop_trace_executed;
    SQInteger _hot_count;
    SQInteger _fail_count;
    SQInteger _guard_fail_count;
    SQInteger _guard_backoff_until;
    SQInteger _guard_backoff_delay;
    bool RejectedLoop(SQInteger header) const {
        return header >= 0 && (SQUnsignedInteger)(header / 8) < _loop_rejected.size() &&
            (_loop_rejected[(size_t)(header / 8)] & (1u << (header % 8))) != 0;
    }
    SQInteger _version;
    SQJitEligibility _eligibility;
    SQJitFeedback *_feedback;
    SQInteger _compile_gen;
    SQInteger _side_exit_count;
    SQUnsignedInteger _compiled_fb_version;
    SQUnsignedInteger _loop_backedge_count;
    std::vector<SQJitNative *> _retired_entries;
};

bool sqjit_runtime_enabled(SQVM *v);
SQInteger sqjit_hot_threshold(SQVM *v);
void sqjit_on_function_enter(SQVM *v, SQFunctionProto *proto);
bool sqjit_try_execute_closure(SQVM *v, SQClosure *closure, SQObjectPtr *stack, SQInteger nargs, SQObjectPtr &outres);
// A frameless call may borrow only live VM slots. Raw native callers retain
// their existing caller-provided-storage contract and have no VM frame to pop.
bool sqjit_native_call_fits_stack(SQVM *v, SQObjectPtr *stack, SQInteger slots, SQInteger live_slots = -1);
bool sqjit_try_execute_current_loop(SQVM *v, SQInteger header_ip, bool *error = NULL);
SQJitExecResult sqjit_try_execute_current(SQVM *v, SQObjectPtr &outres);
void sqjit_record_side_exit(SQFunctionProto *proto, bool inlined_callee_exit = false);
void sqjit_release_proto(SQFunctionProto *proto);

#endif // _SQJIT_H_
