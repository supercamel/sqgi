/* Compiled-artifact lifetime is independent of execution policy. */
#include "sqpcheader.h"
#include "sqjit.h"
#include "sqjit_backend.h"
#include "sqjit_object_plan.h"
#include "sqjit_feedback.h"

SQJitProto::SQJitProto()
{
    _entry = NULL;
    _hot_count = 0;
    _fail_count = 0;
    _guard_fail_count = 0;
    _guard_backoff_until = 0;
    _guard_backoff_delay = 0;
    _version = 0;
    _eligibility = SQ_JIT_UNKNOWN;
    _feedback = NULL;
    _compile_gen = 0;
    _side_exit_count = 0;
    _compiled_fb_version = 0;
    _loop_backedge_count = 0;
}

#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
SQJitLoopState *SQJitProto::FindLoop(SQInteger header)
{
    if(_first_loop.header == header) return &_first_loop;
    for(const auto &loop : _other_loops)
        if(loop->header == header) return loop.get();
    return NULL;
}

SQJitLoopState *SQJitProto::AddLoop(SQInteger header)
{
    SQJitLoopState *loop = &_first_loop;
    if(loop->header >= 0) {
        try {
            std::unique_ptr<SQJitLoopState> extra(new SQJitLoopState);
            _other_loops.push_back(std::move(extra));
            loop = _other_loops.back().get();
        } catch(const std::bad_alloc &) {
            return NULL;
        }
    }
    loop->header = header;
    return loop;
}
#endif

SQJitNative::SQJitNative()
{
    _object_plan = NULL;
    _scalarized = false;
    _requires_vm_frame = false;
    _ninstructions = 0;
    _stack_live_slots = -1;
    _stack_storage_slots = -1;
    _direct_entry = NULL;
    _general_tier = SQ_JIT_GENERAL_NONE;
    _native_kind = SQ_JIT_NATIVE_RAW_CODE;
    _base_slot = -1;
    _field_literal_index = -1;
    _array_index = -1;
    _index_slot = -1;
    _setter_count = 0;
    for(SQInteger n = 0; n < SQ_JIT_NATIVE_MAX_SETTERS; n++) {
        _setter_base_slots[n] = -1;
        _setter_field_literal_indices[n] = -1;
        _setter_array_indices[n] = -1;
        _setter_index_slots[n] = -1;
        _setter_value_slots[n] = -1;
    }
    _return_slot = -1;
    _return_shape = SQ_JIT_NATIVE_RETURN_UNKNOWN;
    _return_shape_class = NULL;
    _return_shape_class_weakref = NULL;
    _return_shape_field_index = -1;
    _native_trace_executed = false;

}

SQJitNative::~SQJitNative() {
    if(_return_shape_class_weakref) {
        __ObjRelease(_return_shape_class_weakref);
        _return_shape_class_weakref = NULL;
    }
    delete _object_plan;
}

SQJitProto::~SQJitProto()
{
    if(_entry) {
        _entry->~SQJitNative();
        sq_vm_free(_entry, sizeof(SQJitNative));
    }
    for(SQJitNative *old : _retired_entries) {
        if(old) {
            old->~SQJitNative();
            sq_vm_free(old, sizeof(SQJitNative));
        }
    }
    delete _feedback;
}
