/* Per-prototype type, class-shape, and callee feedback collection. */
#include "sqpcheader.h"
#include "sqvm.h"
#include "sqtable.h"
#include "sqclass.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqjit_feedback.h"

SQJitFeedback::SQJitFeedback(SQInteger nparams, SQInteger ninstructions)
    : param_types(nparams > 0 ? (size_t)nparams : 0, 0),
      param_classes(nparams > 0 ? (size_t)nparams : 0),
      param_class_state(nparams > 0 ? (size_t)nparams : 0, 0),
      sites(ninstructions > 0 ? (size_t)ninstructions : 0) {}

// Most bytecodes only record type masks. Allocate polymorphic entries on first use.
template <typename T>
static bool ensure_entries(std::unique_ptr<T[]> &entries) {
    if(!entries) entries.reset(new (std::nothrow) T[SQ_JIT_FB_MAX_POLY]);
    return entries != nullptr;
}

SQJitFeedback *SQJitFeedback::TryCreate(SQInteger nparams, SQInteger ninstructions) noexcept {
    try {
        return new SQJitFeedback(nparams, ninstructions);
    } catch(const std::exception &) {
        // Vector construction can exceed capacity or exhaust memory. The VM can run without feedback.
        return nullptr;
    }
}

static inline SQObjectPtr weak_of(const SQObjectPtr &o) {
    if(ISREFCOUNTED(sq_type(o))) {
        return SQObjectPtr(_refcounted(o)->GetWeakRef(sq_type(o)));
    }
    return SQObjectPtr();
}

static inline bool weak_matches_ptr(const SQObjectPtr &wr, const void *ptr, SQObjectType want) {
    if(sq_type(wr) != OT_WEAKREF) return false;
    const SQObject &target = _weakref(wr)->_obj;
    return sq_type(target) == want && (const void *)(uintptr_t)_rawval(target) == ptr;
}

void sqjit_feedback_record_entry(SQJitFeedback *fb, const SQObjectPtr *stack, SQInteger nparams) {
    if(!fb || !stack) return;
    fb->sample_count++;
    SQInteger n = (SQInteger)fb->param_types.size();
    if(nparams < n) n = nparams;
    for(SQInteger i = 0; i < n; ++i) {
        uint16_t m = sqjit_type_mask_of(sq_type(stack[i]));
        if((fb->param_types[i] & m) != m) {
            fb->param_types[i] |= m;
            fb->version++;
        }
        if(sq_type(stack[i]) == OT_INSTANCE) {
            SQClass *cls = _instance(stack[i])->_class;
            if(fb->param_class_state[i] == 0) {
                fb->param_classes[i] = SQObjectPtr(cls->GetWeakRef(OT_CLASS));
                fb->param_class_state[i] = 1;
                fb->version++;
            } else if(fb->param_class_state[i] == 1 && !weak_matches_ptr(fb->param_classes[i], cls, OT_CLASS)) {
                fb->param_classes[i].Null();
                fb->param_class_state[i] = 2;
                fb->version++;
            }
        } else if(fb->param_class_state[i] == 1) {
            fb->param_classes[i].Null();
            fb->param_class_state[i] = 2;
            fb->version++;
        }
    }
}

void sqjit_feedback_record_arith(SQJitFeedback *fb, SQInteger ip, const SQObjectPtr &lhs, const SQObjectPtr &rhs) {
    if(!fb || ip < 0 || ip >= (SQInteger)fb->sites.size()) return;
    auto &s = fb->sites[(size_t)ip];
    uint16_t lm = sqjit_type_mask_of(sq_type(lhs));
    uint16_t rm = sqjit_type_mask_of(sq_type(rhs));
    if((s.lhs_types & lm) != lm || (s.rhs_types & rm) != rm) {
        s.lhs_types |= lm;
        s.rhs_types |= rm;
        fb->version++;
    }
    if(sq_type(lhs) == OT_INSTANCE && s.shape_count < SQ_JIT_FB_MEGAMORPHIC) {
        SQClass *cls = _instance(lhs)->_class;
        if(!cls || !cls->_locked) return;
        for(uint8_t k = 0; k < s.shape_count; ++k) {
            if(weak_matches_ptr(s.shapes[k].weak_class, cls, OT_CLASS)) return;
        }
        if(s.shape_count < SQ_JIT_FB_MAX_POLY) {
            if(!ensure_entries(s.shapes)) return;
            auto &e = s.shapes[s.shape_count++];
            e.weak_class = cls->GetWeakRef(OT_CLASS);
            e.member_index = -1;
            e.val_types = 0;
            e.is_method = true;
            fb->version++;
        } else {
            s.shape_count = SQ_JIT_FB_MEGAMORPHIC;
            fb->version++;
        }
    }
}

static void record_member_common(SQJitFeedback *fb, SQInteger ip, const SQObjectPtr &recv,
                                 const SQObjectPtr &key, const SQObjectPtr &val) {
    if(!fb || ip < 0 || ip >= (SQInteger)fb->sites.size()) return;
    auto &s = fb->sites[(size_t)ip];
    uint16_t rm = sqjit_type_mask_of(sq_type(recv));
    uint16_t km = sqjit_type_mask_of(sq_type(key));
    uint16_t vm = sqjit_type_mask_of(sq_type(val));
    if((s.lhs_types & rm) != rm || (s.rhs_types & km) != km || (s.res_types & vm) != vm) {
        s.lhs_types |= rm;
        s.rhs_types |= km;
        s.res_types |= vm;
        fb->version++;
    }
    if(sq_type(recv) == OT_INSTANCE && sq_type(key) == OT_STRING && s.shape_count < SQ_JIT_FB_MEGAMORPHIC) {
        SQClass *cls = _instance(recv)->_class;
        if(!cls || !cls->_locked) return;
        for(uint8_t k = 0; k < s.shape_count; ++k) {
            if(weak_matches_ptr(s.shapes[k].weak_class, cls, OT_CLASS)) {
                if((s.shapes[k].val_types & vm) != vm) {
                    s.shapes[k].val_types |= vm;
                    fb->version++;
                }
                return;
            }
        }
        SQObjectPtr idx;
        if(!cls->_members->Get(key, idx)) return;
        if(s.shape_count >= SQ_JIT_FB_MAX_POLY) {
            s.shape_count = SQ_JIT_FB_MEGAMORPHIC;
            fb->version++;
            return;
        }
        if(!ensure_entries(s.shapes)) return;
        auto &e = s.shapes[s.shape_count++];
        e.weak_class = SQObjectPtr(cls->GetWeakRef(OT_CLASS));
        e.member_index = (int32_t)_member_idx(idx);
        e.is_method = _ismethod(idx) ? 1 : 0;
        e.val_types = vm;
        fb->version++;
    }
}

void sqjit_feedback_record_member_get(SQJitFeedback *fb, SQInteger ip, const SQObjectPtr &recv,
                                      const SQObjectPtr &key, const SQObjectPtr &val) {
    record_member_common(fb, ip, recv, key, val);
}

void sqjit_feedback_record_member_set(SQJitFeedback *fb, SQInteger ip, const SQObjectPtr &recv,
                                      const SQObjectPtr &key, const SQObjectPtr &val) {
    record_member_common(fb, ip, recv, key, val);
}

void sqjit_feedback_record_call(SQJitFeedback *fb, SQInteger ip, const SQObjectPtr &callee,
                                const SQObjectPtr &recv, const SQObjectPtr *res) {
    if(!fb || ip < 0 || ip >= (SQInteger)fb->sites.size()) return;
    auto &s = fb->sites[(size_t)ip];
    uint16_t cm = sqjit_type_mask_of(sq_type(callee));
    uint16_t rm = sqjit_type_mask_of(sq_type(recv));
    if((s.lhs_types & cm) != cm || (s.rhs_types & rm) != rm) {
        s.lhs_types |= cm;
        s.rhs_types |= rm;
        fb->version++;
    }
    if(res) {
        uint16_t vm = sqjit_type_mask_of(sq_type(*res));
        if((s.res_types & vm) != vm) {
            s.res_types |= vm;
            fb->version++;
        }
    }
    if(s.call_count >= SQ_JIT_FB_MEGAMORPHIC) return;
    auto ct = sq_type(callee);
    if(ct != OT_CLOSURE && ct != OT_NATIVECLOSURE && ct != OT_CLASS) return;
    const void *tptr = (const void *)(uintptr_t)_rawval(callee);
    SQClass *rcls = (sq_type(recv) == OT_INSTANCE) ? _instance(recv)->_class : NULL;
    for(uint8_t k = 0; k < s.call_count; ++k) {
        if(weak_matches_ptr(s.calls[k].weak_target, tptr, ct)) {
            if(!rcls || weak_matches_ptr(s.calls[k].weak_class, rcls, OT_CLASS)) return;
        }
        if(!rcls && ct == OT_CLOSURE && sq_type(s.calls[k].weak_target) == OT_WEAKREF &&
           sq_type(_weakref(s.calls[k].weak_target)->_obj) == OT_CLOSURE) {
            SQClosure *ex = _closure(_weakref(s.calls[k].weak_target)->_obj);
            SQClosure *cur = _closure(callee);
            if(ex->_function == cur->_function && !ex->_env && !cur->_env) {
                if(!s.calls[k].proto_only) {
                    s.calls[k].proto_only = 1;
                    fb->version++;
                }
                return;
            }
        }
    }
    if(s.call_count >= SQ_JIT_FB_MAX_POLY) {
        s.call_count = SQ_JIT_FB_MEGAMORPHIC;
        fb->version++;
        return;
    }
    if(!ensure_entries(s.calls)) return;
    auto &e = s.calls[s.call_count++];
    e.weak_target = weak_of(callee);
    if(rcls) e.weak_class = SQObjectPtr(rcls->GetWeakRef(OT_CLASS));
    fb->version++;
}

void sqjit_feedback_record_return(SQJitFeedback *fb, const SQObjectPtr &val) {
    if(!fb) return;
    uint16_t m = sqjit_type_mask_of(sq_type(val));
    if((fb->ret_types & m) != m) {
        fb->ret_types |= m;
        fb->version++;
    }
}
