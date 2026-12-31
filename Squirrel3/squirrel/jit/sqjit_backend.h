/*  see copyright notice in squirrel.h */
#ifndef _SQJIT_BACKEND_H_
#define _SQJIT_BACKEND_H_

#include "sqopcodes.h"
#include "sqjit_code.h"

struct SQClosure;
struct SQClass;
struct SQFunctionProto;
struct SQObjectPtr;
struct SQJitProto;
struct SQJitObjectPlan;

enum SQJitNativeStatus {
    SQ_JIT_NATIVE_GUARD_FAILED = 0,
    SQ_JIT_NATIVE_RETURNED = 1,
    // result is an integer bytecode IP. Completed effects and incoming state
    // for that instruction are already published; never restart this function.
    SQ_JIT_NATIVE_SIDE_EXIT = 2,
    // A Squirrel exception was raised inside a native helper; unwind via SQ_THROW.
    SQ_JIT_NATIVE_ERROR = 3,
    // A coroutine suspended inside a native helper; return yielded value without leaving frame.
    SQ_JIT_NATIVE_SUSPENDED = 4
};

typedef SQInteger (*SQJitNativeObjectFn)(SQObjectPtr *, SQObjectPtr *, SQClosure *);
typedef SQInteger (*SQJitNativeLoopFn)(SQObjectPtr *, SQInteger *, SQClosure *);
typedef SQInteger (*SQJitDirectFn)(struct SQVM *, SQClosure *, SQInteger, SQObjectPtr *);

enum SQJitGeneralTier : unsigned char { SQ_JIT_GENERAL_NONE, SQ_JIT_GENERAL_DIRECT, SQ_JIT_GENERAL_SSA };

enum SQJitNativeKind {
    SQ_JIT_NATIVE_RAW_CODE = 0,
    SQ_JIT_NATIVE_FIELD_ACCESSOR,
    SQ_JIT_NATIVE_FIELD_ARRAY_CONST_ACCESSOR,
    SQ_JIT_NATIVE_FIELD_ARRAY_DYNAMIC_ACCESSOR,
    SQ_JIT_NATIVE_FIELD_ARRAY_CHECKED_ACCESSOR,
    SQ_JIT_NATIVE_FIELD_ARRAY_CHECKED_SETTER,
    SQ_JIT_NATIVE_FIELD_ARRAY_CHECKED_FLOAT_SETTER,
    SQ_JIT_NATIVE_FIELD_ARRAY_LEN_ACCESSOR,
    SQ_JIT_NATIVE_SETTER,
    SQ_JIT_NATIVE_NUMERIC_ABS,
    SQ_JIT_NATIVE_NUMERIC_MIN,
    SQ_JIT_NATIVE_NUMERIC_MAX,
    SQ_JIT_NATIVE_NUMERIC_CLAMP,
    SQ_JIT_NATIVE_BYTE_SCAN,
    SQ_JIT_NATIVE_BYTE_CURSOR,
    SQ_JIT_NATIVE_APPEND_LITERAL,
    SQ_JIT_NATIVE_BYTE_LOAD,
    SQ_JIT_NATIVE_STRING_STRIP,
    SQ_JIT_NATIVE_TABLE_LOOKUP,
    SQ_JIT_NATIVE_FIELD_PAIR
};

enum SQJitNativeReturnShape {
    SQ_JIT_NATIVE_RETURN_UNKNOWN = 0,
    SQ_JIT_NATIVE_RETURN_ARRAY_FIELD_INSTANCE = 1
};

enum SQJitRejectCategory {
    SQ_JIT_REJECT_UNKNOWN = 0,
    SQ_JIT_REJECT_INVALID_BYTECODE,
    SQ_JIT_REJECT_OPCODE,
    SQ_JIT_REJECT_LOOP,
    SQ_JIT_REJECT_ARRAY,
    SQ_JIT_REJECT_ARRAY_APPEND,
    SQ_JIT_REJECT_MEMBER,
    SQ_JIT_REJECT_CALL,
    SQ_JIT_REJECT_CONSTRUCTOR,
    SQ_JIT_REJECT_GUARD,
    SQ_JIT_REJECT_WRITE,
    SQ_JIT_REJECT_RESOURCE,
    SQ_JIT_REJECT_OTHER,
    SQ_JIT_REJECT_COUNT
};

enum SQJitBackendKind {
    SQ_JIT_BACKEND_NONE = 0,
    SQ_JIT_BACKEND_CPP,
    SQ_JIT_BACKEND_X64,
    SQ_JIT_BACKEND_AARCH64,
    SQ_JIT_BACKEND_LLVM
};

struct SQJitCompileResult {
    bool compiled;
    bool retryable;
    SQJitBackendKind backend;
    SQJitRejectCategory category;
    SQInteger ip;
    const char *reason; // static diagnostic text

    explicit operator bool() const { return compiled; }
    static SQJitCompileResult Success(SQJitBackendKind backend) {
        return {true, false, backend, SQ_JIT_REJECT_UNKNOWN, -1, NULL};
    }
};

// One attempt owns its failure details; there is no global failure side channel.
class SQJitCompileAttempt {
public:
    SQJitCompileAttempt(SQFunctionProto *proto, SQJitBackendKind backend);
    void SetIP(SQInteger ip) { result.ip = ip; }
    void MarkTransient() { result.retryable = true; }
    bool Reject(SQInteger ip, SQJitRejectCategory category, const char *reason);
    SQJitCompileResult Finish(bool compiled) const;
private:
    SQFunctionProto *proto;
    SQJitCompileResult result;
};

enum {
    SQ_JIT_NATIVE_MAX_SETTERS = 4
};

struct SQJitNative {
    SQJitNative();
    ~SQJitNative();
    SQJitObjectPlan *_object_plan;
    bool _scalarized;
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
    // A method trace borrows the caller's argument area. It cannot run
    // after StartCall has already installed a new VM frame.
    bool _method_trace = false;
#endif
#if SQJIT_HAS_X64_NATIVE
    // The scalar wrapper supplies a second private output for caught errors.
    bool _caught_output = false;
    // Frame-only entries can publish their real RETURN operand. This keeps
    // slot zero intact when it is also the caller's constructor receiver.
    static constexpr SQInteger PRIVATE_RESULT = -2;
    SQInteger _frame_return = PRIVATE_RESULT; // -1 for a void return
#endif
    // Side-exiting code requires the callee's real VM frame. Frameless native
    // calls must reject this artifact before executing any of its effects.
    bool _requires_vm_frame;
    SQInteger _ninstructions;
    // Exclusive upper bound of VM slots that can receive reference owners.
    // -1 means the backend has not supplied a tighter bound than stacksize.
    SQInteger _stack_live_slots;
    // Allocated VM storage needed by this entry. Lowered object programs may
    // have a different register extent from their source prototype; -1 uses
    // the source stacksize for backends that do not supply a bound.
    SQInteger _stack_storage_slots;
    SQJitCode _code;
    void *_direct_entry; // Optional fast native-to-native entry (SQJitDirectFn)
    SQJitGeneralTier _general_tier;
    SQInteger _native_kind;
    // Entry points that borrow live caller registers run only on a direct
    // VM call. After a miss, the installed callee frame runs the bytecode.
    bool DirectOnly() const {
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
        if(_method_trace) return true;
#endif
        return _native_kind == SQ_JIT_NATIVE_TABLE_LOOKUP;
    }
    // A speculative native caller cannot replay these stores on bailout.
    bool HasUnloggedStores() const {
        return _has_heap_stores ||
            _native_kind == SQ_JIT_NATIVE_SETTER || _native_kind == SQ_JIT_NATIVE_BYTE_CURSOR ||
            _native_kind == SQ_JIT_NATIVE_APPEND_LITERAL ||
            _native_kind == SQ_JIT_NATIVE_FIELD_ARRAY_CHECKED_SETTER ||
            _native_kind == SQ_JIT_NATIVE_FIELD_ARRAY_CHECKED_FLOAT_SETTER;
    }
    bool _has_heap_stores = false;
    SQInteger _base_slot;
    SQInteger _field_literal_index;
    SQInteger _array_index;
    SQInteger _index_slot;
    SQInteger _setter_count;
    SQInteger _setter_base_slots[SQ_JIT_NATIVE_MAX_SETTERS];
    SQInteger _setter_field_literal_indices[SQ_JIT_NATIVE_MAX_SETTERS];
    SQInteger _setter_array_indices[SQ_JIT_NATIVE_MAX_SETTERS];
    SQInteger _setter_index_slots[SQ_JIT_NATIVE_MAX_SETTERS];
    SQInteger _setter_value_slots[SQ_JIT_NATIVE_MAX_SETTERS];
    SQInteger _return_slot;
    SQInteger _return_shape;
    SQClass *_return_shape_class;
    SQWeakRef *_return_shape_class_weakref = NULL;
    SQInteger _return_shape_field_index;
    bool _native_trace_executed;
};

SQJitCompileResult sqjit_backend_compile_proto(SQFunctionProto *proto, SQObjectPtr *entry_stack,
    SQClosure *closure, SQJitNative *native, bool allow_side_exits = false);
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
bool sqjit_try_method_trace(SQFunctionProto *proto, SQObjectPtr *stack, SQClosure *closure, SQJitNative *native, SQInteger live);
#endif
#if SQJIT_HAS_X64_NATIVE
bool sqjit_x64_try_arena(SQFunctionProto *proto, SQObjectPtr *stack, SQClosure *closure,
    SQJitNative *native);
#elif SQJIT_HAS_EXTERNAL_NATIVE
bool sqjit_a64_arena_candidate(SQFunctionProto *proto, SQObjectPtr *stack);
#endif
bool sqjit_backend_loop_find_region(SQFunctionProto *proto, SQInteger header_ip,
    SQInteger *start_ip, SQInteger *end_ip, SQInteger *exit_ip);
SQJitCompileResult sqjit_backend_compile_loop(SQFunctionProto *proto, SQObjectPtr *entry_stack,
    SQClosure *closure, SQInteger start_ip, SQInteger header_ip,
    SQInteger end_ip, SQInteger exit_ip, SQJitProto *jit,
    SQJitCode *destination = NULL); // Explicit destinations must be empty.
const SQChar *sqjit_diag_proto_name(SQFunctionProto *proto);
const char *sqjit_diag_reject_category_name(SQJitRejectCategory category);
bool sqjit_diag_trace_enabled(SQFunctionProto *proto);
void sqjit_diag_record_reject(SQFunctionProto *proto, const SQJitCompileResult &result);

#endif // _SQJIT_BACKEND_H_
