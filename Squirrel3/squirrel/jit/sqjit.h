/*  see copyright notice in squirrel.h */
#ifndef _SQJIT_H_
#define _SQJIT_H_

#include "sqopcodes.h"
#include "sqjit_code.h"
#include <memory>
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

struct SQJitProto;
SQJitProto *sqjit_ensure_proto(SQFunctionProto *proto);

// An installed mapping and its retry state belong to one bytecode header.
struct SQJitLoopState {
    SQJitCode code;
#if SQJIT_HAS_EXTERNAL_NATIVE
    // Either mapping can be active during re-entry. Keep both for this header
    // until the prototype dies, including while sibling headers compile.
    SQJitCode alternate_code;
    bool alternate_attempted = false, prefer_alternate = false;
#endif
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
    // Call targets can change between invocations of a higher-order loop.
    SQInteger callback_slot = -1;
    SQUnsignedInteger callback_hint = 0; // Scheduling only, never dereferenced.
    std::vector<SQObjectPtr> rejected_callbacks;
#endif
    SQInteger header = -1, exit = -1;
    SQInteger hot_count = 0, fail_count = 0, guard_fail_count = 0;
    SQInteger backoff_until = 0, backoff_delay = 0;
    bool trace_executed = false;
    bool has_succeeded = false;
};

bool sqjit_compile_string_method(SQFunctionProto *proto, SQJitNative *native);
bool sqjit_compile_byte_cursor(SQFunctionProto *proto, SQJitNative *native);
bool sqjit_compile_byte_load(SQFunctionProto *proto, SQJitNative *native);
bool sqjit_compile_byte_scan(SQFunctionProto *proto, SQJitNative *native);

struct SQJitProto {
    SQJitProto();
    ~SQJitProto();
    // Keep the fields consulted on every call and conditional jump together.
    SQJitNative *_entry;
    SQJitEligibility _eligibility;
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
    // A permanently rejected function can still have independently compiled
    // loops. Once a loop watches a callback, keep checking it on entry.
    bool _watches_callback = false;
#endif
    // Bytecode is immutable: rejected regions must not be rediscovered when
    // a branch-heavy function exceeds a small eviction cache. One bit per IP.
    std::vector<unsigned char> _loop_rejected;
    SQJitProto(const SQJitProto &) = delete;
    SQJitProto &operator=(const SQJitProto &) = delete;
#if SQJIT_HAS_X64_NATIVE
    std::unique_ptr<SQJitCode> _checked_leaf;
#endif
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
    std::vector<unsigned char> _short_counted_headers;
    static bool ShortIntegerRange(const SQObject &counter, const SQObject &bound) {
        if(sq_type(counter) != OT_INTEGER || sq_type(bound) != OT_INTEGER) return false;
        const SQInteger lo = _integer(counter), hi = _integer(bound);
        // Unsigned subtraction keeps the distance exact even across zero.
        return lo >= hi || (SQUnsignedInteger)hi - (SQUnsignedInteger)lo < 8;
    }
#endif
#if SQJIT_HAS_EXTERNAL_NATIVE
    std::vector<unsigned char> _streaming_store_headers;
    static bool LongStoreRange(const SQObject &counter, const SQObject &bound) {
        // 1,024 distinct array writes already need about 64 KiB of undo
        // entries before the index, pins and capacity growth.
        if(sq_type(counter) != OT_INTEGER || sq_type(bound) != OT_INTEGER) return false;
        const SQInteger lo = _integer(counter), hi = _integer(bound);
        return lo < hi && (SQUnsignedInteger)hi - (SQUnsignedInteger)lo > 1024;
    }
#endif
    SQJitLoopState _first_loop;
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
    // Native entry may re-enter the VM. Growing this index must leave the
    // active loop state and every installed mapping at their original address.
    std::vector<std::unique_ptr<SQJitLoopState>> _other_loops;
    SQJitLoopState *FindLoop(SQInteger header);
    SQJitLoopState *AddLoop(SQInteger header);
#endif
    struct LoopRegion { SQInteger header, start, end, exit; };
    std::vector<LoopRegion> _loop_regions;
    bool MayEnterLoop(SQInteger header) const {
#if !SQJIT_HAS_X64_NATIVE && !SQJIT_HAS_EXTERNAL_NATIVE
        if(_first_loop.code.Entry() && _first_loop.header != header) return false;
        if(_first_loop.fail_count && _first_loop.header == header && !_first_loop.code.Entry()) return false;
#endif
        return !RejectedLoop(header);
    }
    SQInteger _hot_count;
    SQInteger _fail_count;
    SQInteger _guard_fail_count;
    SQInteger _guard_backoff_until;
    SQInteger _guard_backoff_delay;
    static bool HasHeader(const std::vector<unsigned char> &bits, SQInteger header) {
        return header >= 0 && (SQUnsignedInteger)(header / 8) < bits.size() &&
            (bits[(size_t)(header / 8)] & (1u << (header % 8))) != 0;
    }
    static void MarkHeader(std::vector<unsigned char> &bits, SQInteger header);
    bool RejectedLoop(SQInteger header) const { return HasHeader(_loop_rejected, header); }
    SQInteger _version;
    SQJitFeedback *_feedback;
    SQInteger _compile_gen;
    SQInteger _side_exit_count;
    SQUnsignedInteger _compiled_fb_version;
    SQUnsignedInteger _loop_backedge_count;
    std::vector<SQJitNative *> _retired_entries;
};

#if SQJIT_HAS_X64_NATIVE
void sqjit_try_initializer(SQVM *v, SQFunctionProto *proto, SQObjectPtr &outres);
#endif
bool sqjit_runtime_enabled(SQVM *v);
SQInteger sqjit_hot_threshold(SQVM *v);
void sqjit_on_function_enter(SQVM *v, SQFunctionProto *proto);
bool sqjit_try_execute_closure(SQVM *v, SQClosure *closure, SQObjectPtr *stack, SQInteger nargs, SQObjectPtr &outres);
// An argument array provides exactly nargs slots unless its owner supplies a
// larger capacity. For VM storage the dispatcher checks the physical stack.
bool sqjit_try_execute_closure(SQVM *v, SQClosure *closure, SQObjectPtr *stack,
    SQInteger nargs, SQObjectPtr &outres, SQInteger raw_capacity);
// Native callers supply an absolute stack index and an output object.
// Bytecode CALL supplies frame-relative registers and can discard its result.
bool sqjit_try_execute_vm_call(SQVM *v, SQClosure *closure, SQInteger first, SQInteger nargs, SQObjectPtr &out);
bool sqjit_try_execute_vm_call(SQVM *v, SQClosure *closure, const SQInstruction &call);
// A frameless call may borrow only live VM slots. Raw native callers retain
// their existing caller-provided-storage contract and have no VM frame to pop.
bool sqjit_native_call_fits_stack(SQVM *v, SQObjectPtr *stack, SQInteger slots, SQInteger live_slots = -1);
bool sqjit_compile_byte_fold(SQFunctionProto *proto, const SQJitProto::LoopRegion &region, SQJitCode &code);
bool sqjit_compile_byte_pack(SQFunctionProto *proto, const SQJitProto::LoopRegion &region, SQJitCode &code);
bool sqjit_compile_byte_search(SQFunctionProto *proto, const SQJitProto::LoopRegion &region, SQJitCode &code);
bool sqjit_try_execute_current_loop(SQVM *v, SQInteger header_ip, bool *error = NULL);
SQJitExecResult sqjit_try_execute_current(SQVM *v, SQObjectPtr &outres);
void sqjit_record_side_exit(SQFunctionProto *proto, bool inlined_callee_exit = false);
void sqjit_release_proto(SQFunctionProto *proto);

#endif // _SQJIT_H_
