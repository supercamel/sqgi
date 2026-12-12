/* Per-prototype type, class-shape, and callee feedback for speculative JIT compilation. */
#ifndef _SQJIT_FEEDBACK_H_
#define _SQJIT_FEEDBACK_H_

#include "sqpcheader.h"
#include "sqobject.h"
#include <memory>
#include <stdint.h>
#include <vector>

struct SQFunctionProto;
struct SQClass;

enum SQJitTypeMask : uint16_t {
    SQ_FB_NONE     = 0,
    SQ_FB_NULL     = 1u << 0,
    SQ_FB_BOOL     = 1u << 1,
    SQ_FB_INT      = 1u << 2,
    SQ_FB_FLOAT    = 1u << 3,
    SQ_FB_STRING   = 1u << 4,
    SQ_FB_ARRAY    = 1u << 5,
    SQ_FB_TABLE    = 1u << 6,
    SQ_FB_INSTANCE = 1u << 7,
    SQ_FB_CLOSURE  = 1u << 8,
    SQ_FB_NATIVE   = 1u << 9,
    SQ_FB_CLASS    = 1u << 10,
    SQ_FB_OTHER    = 1u << 11
};

static inline uint16_t sqjit_type_mask_of(SQObjectType t) {
    switch(t) {
    case OT_NULL:          return SQ_FB_NULL;
    case OT_BOOL:          return SQ_FB_BOOL;
    case OT_INTEGER:       return SQ_FB_INT;
    case OT_FLOAT:         return SQ_FB_FLOAT;
    case OT_STRING:        return SQ_FB_STRING;
    case OT_ARRAY:         return SQ_FB_ARRAY;
    case OT_TABLE:         return SQ_FB_TABLE;
    case OT_INSTANCE:      return SQ_FB_INSTANCE;
    case OT_CLOSURE:       return SQ_FB_CLOSURE;
    case OT_NATIVECLOSURE: return SQ_FB_NATIVE;
    case OT_CLASS:         return SQ_FB_CLASS;
    default:               return SQ_FB_OTHER;
    }
}

enum { SQ_JIT_FB_MAX_POLY = 6, SQ_JIT_FB_MEGAMORPHIC = 7 };

struct SQJitShapeEntry {
    SQObjectPtr weak_class; // OT_WEAKREF -> SQClass
    int32_t member_index = -1;
    uint16_t val_types = 0;
    uint8_t is_method = 0;
};

struct SQJitCallEntry {
    SQObjectPtr weak_target; // OT_WEAKREF -> SQClosure / SQNativeClosure / SQClass
    SQObjectPtr weak_class;  // OT_WEAKREF -> receiver SQClass (or OT_NULL)
    uint8_t proto_only = 0;  // 1 if multiple closures with same SQFunctionProto were seen
};

struct SQJitSiteFeedback {
    uint16_t lhs_types = 0;
    uint16_t rhs_types = 0;
    uint16_t res_types = 0;
    uint8_t shape_count = 0; // Above SQ_JIT_FB_MAX_POLY means megamorphic.
    uint8_t call_count = 0;  // Above SQ_JIT_FB_MAX_POLY means megamorphic.
    std::unique_ptr<SQJitShapeEntry[]> shapes;
    std::unique_ptr<SQJitCallEntry[]> calls;
};

struct SQJitFeedback {
    static SQJitFeedback *TryCreate(SQInteger nparams, SQInteger ninstructions) noexcept;
    explicit SQJitFeedback(SQInteger nparams, SQInteger ninstructions);
    SQInteger sample_count = 0;
    uint64_t version = 0; // Incremented whenever any type mask or polymorphic entry widens.
    uint16_t ret_types = 0; // Observed return value SQJitTypeMask.
    bool active = true; // False once warmup window completes until a side-exit re-enables profiling.
    SQInteger next_compile_hot = 0; // Deferred general-tier compilation threshold for non-looping protos.
    std::vector<uint16_t> param_types;
    std::vector<SQObjectPtr> param_classes; // OT_WEAKREF -> SQClass (monomorphic class hint)
    std::vector<uint8_t> param_class_state; // 0 = unset, 1 = mono, 2 = poly/non-inst
    std::vector<SQJitSiteFeedback> sites;
};

void sqjit_feedback_record_entry(SQJitFeedback *fb, const SQObjectPtr *stack, SQInteger nparams);
void sqjit_feedback_record_arith(SQJitFeedback *fb, SQInteger ip, const SQObjectPtr &lhs, const SQObjectPtr &rhs);
void sqjit_feedback_record_member_get(SQJitFeedback *fb, SQInteger ip, const SQObjectPtr &recv,
                                      const SQObjectPtr &key, const SQObjectPtr &val);
void sqjit_feedback_record_member_set(SQJitFeedback *fb, SQInteger ip, const SQObjectPtr &recv,
                                      const SQObjectPtr &key, const SQObjectPtr &val);
void sqjit_feedback_record_call(SQJitFeedback *fb, SQInteger ip, const SQObjectPtr &callee,
                                const SQObjectPtr &recv, const SQObjectPtr *res = NULL);
void sqjit_feedback_record_return(SQJitFeedback *fb, const SQObjectPtr &val);

#endif // _SQJIT_FEEDBACK_H_
