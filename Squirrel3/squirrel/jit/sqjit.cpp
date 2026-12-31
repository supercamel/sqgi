/*  see copyright notice in squirrel.h */
#include "sqpcheader.h"
#include "sqfuncproto.h"
#include "sqbytecode.h"
#include "sqvm.h"
#include "sqclosure.h"
#include "sqstring.h"
#include "sqjit.h"
#include "sqjit_call_window.h"
#include "sqjit_backend.h"
#include "sqjit_platform.h"
#include "sqjit_specialize.h"
#include "sqjit_context.h"
#include "sqjit_diagnostics.h"
#include "sqjit_policy.h"
#include "sqjit_object_plan.h"
#include "sqjit_feedback.h"
#include "sqjit_compile_timer.h"
#include <new>

SQJitProto *sqjit_ensure_proto(SQFunctionProto *proto)
{
    if(!proto->_jit) {
        void *storage = sq_vm_malloc(sizeof(SQJitProto));
        if(storage) proto->_jit = new (storage) SQJitProto();
        if(!proto->_jit) {
            return NULL;
        }
    }
    return proto->_jit;
}

#if SQJIT_HAS_EXTERNAL_NATIVE
// A method trace can forward an object from one call to the next and
// commit their writes together. A direct native call cannot replay those
// writes when a later guard fails. Keep loops on the loop compiler.
static bool prefer_method_trace(const SQFunctionProto *proto, const SQObjectPtr *stack)
{
    if(sq_type(stack[0]) != OT_INSTANCE) return false;
    int calls = 0;
    for(SQInteger i = 0; i < proto->_ninstructions; ++i) {
        const auto &ins = proto->_instructions[i];
        if(ins.op == _OP_JMP && ins._arg1 < 0) return false;
        if(ins.op == _OP_CALL || ins.op == _OP_TAILCALL) ++calls;
    }
    return calls > 1;
}
#endif

static bool sqjit_compile_proto(SQFunctionProto *proto, SQObjectPtr *entry_stack, SQClosure *closure,
    SQJitProto *jit, SQInteger caller_live)
{
    (void)caller_live;
    SQJitContext &ctx = sqjit_context(proto->_sharedstate);
    if(!entry_stack || jit->_entry || jit->_eligibility == SQ_JIT_NEVER) {
        return jit->_entry != NULL;
    }

    if(ctx.collect_stats) {
        ctx.Diagnostics().total.proto_compile_attempts++;
        SQJitDiagProtoStats *entry = sqjit_diag_get_proto(proto);
        if(entry) {
            entry->compile_attempts++;
        }
    }

    SQJitCompileTimer timer(ctx, ctx.proto_timing);
    void *storage = sq_vm_malloc(sizeof(SQJitNative));
    SQJitNative *native = storage ? new (storage) SQJitNative() : NULL;
    if(!native) {
        SQJitCompileResult failure = {false, true, SQ_JIT_BACKEND_NONE,
            SQ_JIT_REJECT_RESOURCE, -1, "compiled artifact allocation failed"};
        sqjit_diag_record_reject(proto, failure);
        jit->_fail_count++;
        if(ctx.collect_stats) {
            ctx.Diagnostics().total.proto_compile_failures++;
            SQJitDiagProtoStats *entry = sqjit_diag_get_proto(proto);
            if(entry) {
                entry->compile_failures++;
                entry->compile_result = failure;
            }
        }
        return false;
    }

    native->_ninstructions = proto->_ninstructions;

    SQJitCompileResult result = sqjit_compile_specialized_proto(proto, entry_stack, native) ?
        SQJitCompileResult::Success(SQ_JIT_BACKEND_CPP) :
        SQJitCompileResult{false, false, SQ_JIT_BACKEND_NONE, SQ_JIT_REJECT_OTHER, -1, NULL};
    if(!result) {
        // Proven allocation elimination and inlining take precedence over
        // materialized native calls. Otherwise warming a constructor/method
        // first can permanently select an entry that repeatedly guards out,
        // preventing the same pure object program from ever scalarizing.
        std::unique_ptr<SQJitObjectPlan> plan(new SQJitObjectPlan());
        bool scalarized = plan->Build(proto,entry_stack,closure);
#if SQJIT_HAS_X64_NATIVE
        if(!scalarized && !plan->retryable && entry_stack && sq_type(entry_stack[0]) == OT_TABLE) {
            plan.reset(new SQJitObjectPlan());
            scalarized = plan->BuildExpanded(proto, entry_stack, closure);
        }
        // Expanding each possible receiver into its own block can push
        // a small graph past the ordinary 512-instruction budget. Prefer
        // indexed storage then, keeping the scalar proof as a fallback.
        if(scalarized && plan->allocations_removed && plan->Lowered()->_ninstructions > 512 &&
           sqjit_x64_try_arena(proto, entry_stack, closure, native))
            result = SQJitCompileResult::Success(SQ_JIT_BACKEND_X64);
#endif
        if(scalarized && !result) {
            plan->body._scalarized = true;
            plan->body._ninstructions = plan->Lowered()->_ninstructions;
            SQJitCompileResult lowered = sqjit_backend_compile_proto(plan->Lowered(),entry_stack,closure,&plan->body);
            if(lowered) {
                native->_code.SetStub((void *)sqjit_object_plan_entry);
                native->_stack_live_slots = plan->body._stack_live_slots;
                native->_stack_storage_slots = plan->body._stack_storage_slots;
                native->_object_plan = plan.release();
                result = lowered;
            }
        }
        if(!result) {
            if(plan->retryable && jit->_fail_count < SQ_JIT_TRANSIENT_RETRY_LIMIT) {
                result = SQJitCompileResult{false, true, SQ_JIT_BACKEND_NONE,
                    SQ_JIT_REJECT_OTHER, -1, "object plan awaits class lock"};
            } else {
#if SQJIT_HAS_EXTERNAL_NATIVE
                const bool preferTrace = prefer_method_trace(proto, entry_stack);
                if(preferTrace && sqjit_try_method_trace(proto, entry_stack, closure, native, caller_live))
                    result = SQJitCompileResult::Success(SQ_JIT_BACKEND_AARCH64);
#elif SQJIT_HAS_X64_NATIVE
                constexpr bool preferTrace = false;
#endif
                if(!result) result = sqjit_backend_compile_proto(proto, entry_stack, closure, native, true);
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
                if(!result && !preferTrace && sqjit_try_method_trace(proto, entry_stack, closure, native, caller_live))
                    result = SQJitCompileResult::Success(SQJIT_HAS_X64_NATIVE ?
                        SQ_JIT_BACKEND_X64 : SQ_JIT_BACKEND_AARCH64);
#endif
                if(!result && plan->retryable) result.retryable = true;
            }
        }
    }
    if(ctx.collect_stats) {
        SQJitDiagProtoStats *entry = sqjit_diag_get_proto(proto);
        if(entry) entry->compile_result = result;
    }
    if(!result) {
        native->~SQJitNative();
        sq_vm_free(native, sizeof(SQJitNative));
        if(jit->_feedback && jit->_feedback->next_compile_hot > jit->_hot_count) {
            return false;
        }
        sqjit_diag_record_reject(proto, result);
        bool transient_reject = result.retryable;
        jit->_fail_count++;
        if(transient_reject && jit->_fail_count < SQ_JIT_TRANSIENT_RETRY_LIMIT) {
            jit->_hot_count = 0;
        }
        else {
            jit->_eligibility = SQ_JIT_NEVER;
            if(jit->_feedback) { delete jit->_feedback; jit->_feedback = NULL; }
        }
        if(ctx.collect_stats) {
            ctx.Diagnostics().total.proto_compile_failures++;
            SQJitDiagProtoStats *entry = sqjit_diag_get_proto(proto);
            if(entry) {
                entry->compile_failures++;
            }
        }
        if(ctx.trace) {
            scprintf(_SC("[sqjit] proto '%s' is not native eligible\n"), sqjit_diag_proto_name(proto));
        }
        return false;
    }

    jit->_entry = native;
    jit->_eligibility = SQ_JIT_NATIVE_CANDIDATE;
    jit->_version++;
    jit->_side_exit_count = 0;
    jit->_compiled_fb_version = jit->_feedback ? (SQUnsignedInteger)jit->_feedback->version : 0;
    if(ctx.collect_stats) {
        ctx.Diagnostics().total.proto_compile_successes++;
        SQJitDiagProtoStats *entry = sqjit_diag_get_proto(proto);
        if(entry) {
            entry->compile_successes++;
        }
    }

    if(ctx.trace) {
        scprintf(_SC("[sqjit] compiled native proto '%s'\n"), sqjit_diag_proto_name(proto));
        if(native->_requires_vm_frame)
            scprintf(_SC("[sqjit] precise side-exit entry '%s'\n"), sqjit_diag_proto_name(proto));
        if(native->_object_plan) {
            const SQJitObjectPlan &plan = *native->_object_plan;
            scprintf(_SC("[sqjit] scalarized '%s': %d allocation sites, %d calls, %d scalar instructions\n"),
                sqjit_diag_proto_name(proto), (SQInt32)plan.allocations_removed,
                (SQInt32)plan.calls_inlined, (SQInt32)plan.Lowered()->_ninstructions);
        }
    }
    return true;
}

bool sqjit_runtime_enabled(SQVM *v)
{
    if(!v) { return false; }
    SQJitContext &ctx = sqjit_context(v->_sharedstate);
    return ctx.enabled;
}

SQInteger sqjit_hot_threshold(SQVM *v)
{
    if(!v) { return 0; }
    SQJitContext &ctx = sqjit_context(v->_sharedstate);
    return ctx.threshold;
}

void sqjit_record_side_exit(SQFunctionProto *proto, bool inlined_callee_exit)
{
    if(!proto || !proto->_jit) return;
    SQJitProto *jit = proto->_jit;
    jit->_side_exit_count++;
    if(jit->_feedback) jit->_feedback->active = true;
    if(!jit->_entry || !jit->_entry->_general_tier) return;
    const bool fb_changed = inlined_callee_exit ||
        (jit->_feedback && jit->_feedback->version != jit->_compiled_fb_version);
    const SQInteger max_gen = 2;
    if((!fb_changed && jit->_side_exit_count >= 64) ||
       (jit->_compile_gen >= max_gen && jit->_side_exit_count >= 64)) {
        jit->_retired_entries.push_back(jit->_entry);
        jit->_entry = NULL;
        jit->_eligibility = SQ_JIT_NEVER;
        if(jit->_feedback) { delete jit->_feedback; jit->_feedback = NULL; }
        return;
    }
    if(fb_changed && jit->_side_exit_count >= 4 && jit->_compile_gen < max_gen) {
        jit->_retired_entries.push_back(jit->_entry);
        jit->_entry = NULL;
        jit->_hot_count = 0;
        if(jit->_feedback) jit->_feedback->next_compile_hot = 0;
        jit->_side_exit_count = 0;
        jit->_guard_fail_count = 0;
        jit->_guard_backoff_until = 0;
        jit->_guard_backoff_delay = 0;
        jit->_compile_gen++;
    }
}

#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
// Keep a successful native loop until ordinary call counts justify a
// second compilation. A specialised final loop can follow setup loops
// that never got hot, so it need not be the first header we encountered.
static bool defer_early_promotion(SQFunctionProto *proto, const SQJitProto &jit)
{
    auto terminal = [&](const SQJitLoopState &loop) {
        if(!loop.has_succeeded || loop.guard_fail_count || loop.exit < 0 ||
           loop.exit >= proto->_ninstructions) return false;
#if SQJIT_HAS_EXTERNAL_NATIVE
        // A fast final loop cannot cover an earlier hot loop rejected by
        // OSR. Give the whole-function arena a chance to compile both.
        auto missedSetup = [&](const SQJitLoopState &setup) {
            return setup.fail_count && !setup.has_succeeded &&
                setup.exit >= 0 && setup.exit <= loop.header;
        };
        if(missedSetup(jit._first_loop)) return false;
        for(const auto &other : jit._other_loops) if(missedSetup(*other)) return false;
        // A short straight-line return expression still leaves the loop
        // doing the hot work. Calls and further control flow can benefit
        // from whole-function compilation.
        for(SQInteger ip = loop.exit; ip < proto->_ninstructions && ip-loop.exit < 32; ++ip) {
            switch(proto->_instructions[ip].op) {
            case _OP_RETURN: return true;
            case _OP_LINE: case _OP_LOAD: case _OP_LOADINT: case _OP_DLOAD:
            case _OP_MOVE: case _OP_DMOVE: case _OP_GETK:
            case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD:
            case _OP_BITW: case _OP_NEG: break;
            default: return false;
            }
        }
        return false;
#else
        return proto->_instructions[loop.exit].op == _OP_RETURN;
#endif
    };
    auto preferred = [](const SQJitLoopState &loop) {
#if SQJIT_HAS_EXTERNAL_NATIVE
        if(loop.prefer_alternate) return loop.alternate_code.prefer_loop_entry;
#endif
        return loop.code.prefer_loop_entry;
    };
    for(const auto &other : jit._other_loops)
        if(preferred(*other) && terminal(*other)) return true;
    const auto &loop = jit._first_loop;
#if SQJIT_HAS_EXTERNAL_NATIVE
    return preferred(loop) && terminal(loop);
#else
    if(!terminal(loop)) return false;
    // A successful final loop may inline an entire method tree. Replacing
    // it just to compile the setup can reintroduce calls on every trip.
    if(preferred(loop)) return true;
    for(SQInteger ip = 0; ip < loop.header; ++ip) {
        switch(proto->_instructions[ip].op) {
        case _OP_LINE: case _OP_LOAD: case _OP_LOADINT: case _OP_LOADFLOAT: case _OP_LOADBOOL: break;
        default: return false;
        }
    }
    return true;
#endif
}

#endif

#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
// The bytecode never changes, but rejecting an inlined callback only rules
// out that callee. Reconsider a bounded number of different prototypes at
// function entry, without an extra lookup on interpreted backedges.
static SQUnsignedInteger callback_param_hint(SQFunctionProto *proto, SQObjectPtr *stack)
{
    SQUnsignedInteger hint = 0;
    for(SQInteger k = 1; k < proto->_nparameters && k < proto->_stacksize; ++k) {
        if(sq_type(stack[k]) == OT_CLOSURE)
            hint = hint * (SQUnsignedInteger)1315423911u ^ (SQUnsignedInteger)(uintptr_t)_closure(stack[k]);
    }
    return hint;
}

static void note_callback_target(SQFunctionProto *proto, SQObjectPtr *stack,
    SQJitLoopState &loop, const SQJitProto::LoopRegion &region)
{
    loop.callback_slot = -1;
    if(!loop.code && loop.rejected_callbacks.size() >= 8) return;
    SQInteger slot = -1;
    bool hasCall = false;
    for(SQInteger pc = region.start; pc <= region.end; ++pc) {
        const auto &op = proto->_instructions[pc];
        if(op.op != _OP_CALL) continue;
        hasCall = true;
        if(op._arg1 > 0 && op._arg1 < proto->_nparameters &&
           op._arg1 < proto->_stacksize && sq_type(stack[op._arg1]) == OT_CLOSURE) {
            slot = op._arg1;
            break;
        }
    }
    if(slot < 0 && hasCall) {
        for(SQInteger k = 1; k < proto->_nparameters && k < proto->_stacksize; ++k) {
            if(sq_type(stack[k]) == OT_CLOSURE) { slot = k; break; }
        }
    }
    if(slot < 0) return;
    auto *cl = _closure(stack[slot]);
    auto *p = cl->_function;
    if(!p) return;
    try {
        if(!loop.code) loop.rejected_callbacks.emplace_back(p->GetWeakRef(OT_FUNCPROTO));
        else loop.rejected_callbacks.clear();
        loop.callback_hint = loop.code ? callback_param_hint(proto, stack)
                                       : (SQUnsignedInteger)(uintptr_t)p;
        loop.callback_slot = slot;
        proto->_jit->_watches_callback = true;
    } catch(const std::bad_alloc &) {
        loop.callback_slot = -1;
    }
}

static void reconsider_callback(SQJitProto *jit, SQJitLoopState &loop, SQObjectPtr *stack,
    SQFunctionProto *proto)
{
    if(loop.callback_slot < 0) return;
    auto &target = stack[loop.callback_slot];
    if(sq_type(target) != OT_CLOSURE) return;
    if(loop.code) {
        // A long run of misses for one callback combination should not defer an
        // already compiled alternative. Hash all closure parameter identities.
        auto hint = callback_param_hint(proto, stack);
        if(hint != loop.callback_hint) {
            loop.callback_hint = hint;
            loop.backoff_until = loop.backoff_delay = loop.guard_fail_count = 0;
        }
        return;
    }
    if(!loop.fail_count || !jit->RejectedLoop(loop.header)) return;
    for(const auto &w : loop.rejected_callbacks) {
        const auto &old = _weakref(w)->_obj;
        if(sq_type(old) == OT_FUNCPROTO && _funcproto(old) == _closure(target)->_function) return;
    }
    loop.fail_count = 0;
    loop.hot_count = 0;
    jit->_loop_rejected[loop.header / 8] &= ~(1u << (loop.header % 8));
}
#endif

void sqjit_on_function_enter(SQVM *v, SQFunctionProto *proto)
{
    if(!v) { return; }
    SQJitContext &ctx = sqjit_context(v->_sharedstate);
    if(!ctx.enabled || !proto) {
        return;
    }
    if(ctx.collect_stats) {
        ctx.Diagnostics().total.proto_enters++;
        SQJitDiagProtoStats *entry = sqjit_diag_get_proto(proto);
        if(entry) {
            entry->enters++;
        }
    }

    SQJitProto *jit = sqjit_ensure_proto(proto);
    if(!jit) {
        return;
    }

    jit->_hot_count++;
    SQClosure *closure = (v && v->ci) ? _closure(v->ci->_closure) : NULL;
    SQObjectPtr *entry_stack = (v && v->ci) ? v->Registers() : NULL;
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
    if(entry_stack && jit->_watches_callback) {
        reconsider_callback(jit, jit->_first_loop, entry_stack, proto);
        for(auto &loop : jit->_other_loops) reconsider_callback(jit, *loop, entry_stack, proto);
    }
#endif
#if !SQJIT_HAS_X64_NATIVE && !SQJIT_HAS_EXTERNAL_NATIVE
    // Both handwritten backends read the live frame and have no consumer
    // for the per-bytecode profiles used by the LLVM general tier.
    SQInteger fb_threshold = ctx.threshold >= 100 ? 64 : 1;
    if(!jit->_feedback && !proto->_bgenerator && jit->_eligibility != SQ_JIT_NEVER &&
       (jit->_hot_count >= fb_threshold || jit->_loop_backedge_count >= (SQUnsignedInteger)fb_threshold)) {
        jit->_feedback = SQJitFeedback::TryCreate(proto->_nparameters, proto->_ninstructions);
        if(!jit->_feedback) return;
    }
    if(jit->_feedback) {
        bool want_fb = (ctx.threshold < 100) || (jit->_side_exit_count > 0) ||
                       (jit->_hot_count <= fb_threshold + 192);
        jit->_feedback->active = want_fb;
    }
    if(jit->_feedback && jit->_feedback->active && entry_stack && (!jit->_entry || jit->_side_exit_count > 0)) {
        sqjit_feedback_record_entry(jit->_feedback, entry_stack, proto->_nparameters);
    }
#endif
    if(jit->_entry && jit->_entry->_general_tier &&
       (jit->_side_exit_count >= 4 || jit->_guard_fail_count >= 4) &&
       jit->_compile_gen < 2 && jit->_feedback &&
       (jit->_feedback->version != jit->_compiled_fb_version || jit->_guard_fail_count >= 4)) {
        // Feedback has widened or epoch invalidated: retire old entry safely and recompile.
        jit->_retired_entries.push_back(jit->_entry);
        jit->_entry = NULL;
        jit->_hot_count = 0;
        jit->_feedback->next_compile_hot = 0;
        jit->_side_exit_count = 0;
        jit->_guard_fail_count = 0;
        jit->_guard_backoff_until = 0;
        jit->_guard_backoff_delay = 0;
        jit->_compile_gen++;
    }
    SQInteger effective_threshold = ctx.threshold;
    if(ctx.threshold >= 100 && proto->_ninstructions > 64) {
        SQInteger scale = proto->_ninstructions / 16;
        if(scale > 32) scale = 32;
        effective_threshold = ctx.ScaledThreshold(scale);
    }
    SQInteger next_compile_hot = jit->_feedback ? jit->_feedback->next_compile_hot : 0;
    bool hot = jit->_hot_count >= effective_threshold;
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
    // Successful loop compilation removes the interpreted backedges that
    // normally heat the enclosing function. Try the whole frame on re-entry.
    // An interpreted first construction locks a class, so allow one immediate
    // retry after a transient rejection before resuming ordinary warmup.
    // Each invocation visits the header before its first backedge. A loop
    // warmed over several calls may therefore stop well below N-1 backedges.
    const bool hotLoop = !hot && !jit->_entry && jit->_eligibility != SQ_JIT_NEVER &&
        jit->_fail_count <= 1 && ctx.threshold > 1 &&
        (jit->_loop_backedge_count >= (SQUnsignedInteger)(ctx.threshold - 1) ||
         (jit->_first_loop.has_succeeded && jit->_first_loop.hot_count >= ctx.threshold));
#if SQJIT_HAS_X64_NATIVE
    if(hotLoop) hot = !defer_early_promotion(proto, *jit);
#else
    // Keep unrelated ARM loops on their existing warmup policy.
    if(hotLoop) hot = sqjit_a64_arena_candidate(proto, entry_stack) && !defer_early_promotion(proto, *jit);
#endif
#endif
    if(hot && jit->_hot_count >= next_compile_hot &&
       !jit->_entry && jit->_eligibility != SQ_JIT_NEVER) {
        if(ctx.collect_stats) {
            ctx.Diagnostics().total.proto_hot++;
            SQJitDiagProtoStats *entry = sqjit_diag_get_proto(proto);
            if(entry) {
                entry->hot++;
            }
        }
        if(ctx.trace) {
            scprintf(_SC("[sqjit] hot proto '%s' reached JIT threshold (hot=%lld, insns=%lld)\n"),
                sqjit_diag_proto_name(proto), (long long)jit->_hot_count, (long long)proto->_ninstructions);
        }
        if(v->ci) {
            const SQInteger live = (SQInteger)v->ci->_prevtop - v->ci->_prevstkbase;
            sqjit_compile_proto(proto, entry_stack, closure, jit, live);
        }
    }
}

namespace {
SQJitCallWindow native_call_window(SQVM *v, SQObjectPtr *stack, SQInteger raw_capacity)
{
    if(!stack) return {};
    SQJitCallWindow window{raw_capacity, raw_capacity};
    SQJitCallWindow::Locate(v, stack, window);
    return window;
}

// Keep the capacity/live pair in registers for the bytecode CALL path.
#if defined(__GNUC__) || defined(__clang__)
__attribute__((always_inline))
#endif
inline bool try_execute_closure(SQVM *v, SQClosure *closure, SQObjectPtr *stack,
    SQInteger nargs, SQObjectPtr &result, const SQJitCallWindow &window)
{
    if(!v || !closure) return false;
    SQJitContext *active = v->_sharedstate->_jit_context;
    SQJitContext &ctx = active ? *active : sqjit_context(v->_sharedstate);
    if(!ctx.enabled || !stack || v->_debughook) return false;
    SQFunctionProto *proto = closure->_function;
    if(proto && proto->_sharedstate != v->_sharedstate) return false;
    ++ctx.proto_tick;
    SQJitProto *jit = proto ? proto->_jit : nullptr;
    SQJitNative *native = jit ? jit->_entry : nullptr;
    // Most calls during backoff cannot enter native code. Keep stats
    // collection and the retry tick on the normal path.
    if(jit && jit->_guard_backoff_until > ctx.proto_tick && !ctx.collect_stats) return false;
    if(ctx.collect_stats) {
        ++ctx.Diagnostics().total.direct_call_attempts;
        SQJitDiagProtoStats *diag = proto ? sqjit_diag_get_proto(proto) : nullptr;
        if(diag) ++diag->direct_attempts;
    }

    constexpr SQInteger unavailable = -1; // A policy or storage miss does not consume the guard budget.
    auto invoke = [&]() -> SQInteger {
        if(!native || proto->_bgenerator || proto->_varparams ||
            proto->_nparameters != nargs || native->_requires_vm_frame)
            return unavailable;
        const SQInteger slots = native->_stack_storage_slots < 0 ? proto->_stacksize : native->_stack_storage_slots;
        if(!window.Fits(slots, native->_stack_live_slots)) return unavailable;
        if(jit->_guard_backoff_until > ctx.proto_tick) {
            if(ctx.collect_stats) sqjit_proto_backoff_active(proto, jit);
            return unavailable;
        }
        if(native->_ninstructions != proto->_ninstructions || !native->_code.Entry()) return unavailable;
        if(native->_native_kind != SQ_JIT_NATIVE_RAW_CODE && !sqjit_native_precheck(native, stack))
            return SQ_JIT_NATIVE_GUARD_FAILED;
        SQJitExecutionScope execution(ctx, v);
        return ((SQJitNativeObjectFn)native->_code.Entry())(stack, &result, closure);
    };
    const SQInteger status = invoke();
    if(status == SQ_JIT_NATIVE_RETURNED &&
       (jit->_guard_fail_count || jit->_guard_backoff_until || jit->_guard_backoff_delay))
        sqjit_proto_note_success(jit);
    if(ctx.collect_stats) {
        SQJitDiagProtoStats *diag = proto ? sqjit_diag_get_proto(proto) : nullptr;
        SQJitDiagStats &total = ctx.Diagnostics().total;
        if(status == SQ_JIT_NATIVE_RETURNED) {
            ++total.direct_call_successes;
            if(diag) ++diag->direct_successes;
        } else {
            ++total.direct_call_misses;
            if(diag) ++diag->direct_misses;
            if(status == SQ_JIT_NATIVE_GUARD_FAILED) {
                ++total.direct_call_guard_failures;
                if(diag) ++diag->direct_guard_failures;
            }
        }
    }
    if(status == SQ_JIT_NATIVE_GUARD_FAILED)
        sqjit_proto_note_guard_fail(proto, jit, SQ_JIT_DIRECT_GUARD_BACKOFF_WEIGHT);
    if(ctx.trace && status == SQ_JIT_NATIVE_RETURNED && !native->_native_trace_executed) {
        native->_native_trace_executed = true;
        scprintf(_SC("[sqjit] executed native proto '%s' by direct call\n"), sqjit_diag_proto_name(proto));
    }
    return status == SQ_JIT_NATIVE_RETURNED;
}

inline bool try_vm_call(SQVM *v, SQClosure *closure, SQInteger first, SQInteger nargs, SQObjectPtr &result)
{
    if(!v || !v->ci) return false;
    const SQJitCallWindow window = SQJitCallWindow::FromIndex(v, first);
    if(window.capacity <= 0 || window.live <= 0 || nargs > window.live || nargs > window.capacity) return false;
    return try_execute_closure(v, closure, &v->_stack._vals[first], nargs, result, window);
}

} // namespace

bool sqjit_native_call_fits_stack(SQVM *v, SQObjectPtr *stack, SQInteger slots, SQInteger live_slots)
{
    return native_call_window(v, stack, slots).Fits(slots, live_slots);
}

bool sqjit_try_execute_closure(SQVM *v, SQClosure *closure, SQObjectPtr *stack, SQInteger nargs, SQObjectPtr &outres)
{
    return sqjit_try_execute_closure(v, closure, stack, nargs, outres, nargs);
}

bool sqjit_try_execute_closure(SQVM *v, SQClosure *closure, SQObjectPtr *stack,
    SQInteger nargs, SQObjectPtr &outres, SQInteger raw_capacity)
{
    const SQJitCallWindow window = raw_capacity < nargs ? SQJitCallWindow{} : native_call_window(v, stack, raw_capacity);
    SQObjectPtr result;
    if(!try_execute_closure(v, closure, stack, nargs, result, window)) return false;
    // Replacing the destination can run a release hook. Finish using the callee first.
    _Swap(outres, result);
    return true;
}

bool sqjit_try_execute_vm_call(SQVM *v, SQClosure *closure, SQInteger first, SQInteger nargs, SQObjectPtr &out)
{
    SQObjectPtr result;
    if(!try_vm_call(v, closure, first, nargs, result)) return false;
    _Swap(out, result);
    return true;
}

bool sqjit_try_execute_vm_call(SQVM *v, SQClosure *closure, const SQInstruction &call)
{
    if(!v || (call._arg0 != 0xff && call._arg0 >= v->_top - v->_stackbase)) return false;
    SQObjectPtr result;
    if(!try_vm_call(v, closure, v->_stackbase + call._arg2, call._arg3, result)) return false;
    // Resolve the destination only after success. The native call can
    // relocate the stack, and releasing the old target can reenter the VM.
    if(call._arg0 != 0xff) _Swap(v->Registers()[call._arg0], result);
    return true;
}

static bool sqjit_find_loop_region(SQFunctionProto *proto, SQJitContext &ctx,
    SQJitProto::LoopRegion &region)
{
    SQJitProto *jit = proto->_jit;
    for(const auto &cached : jit->_loop_regions) {
        if(cached.header == region.header) {
            region = cached;
            return true;
        }
    }

    auto *stats = ctx.collect_stats ? sqjit_diag_get_loop(proto, region.header) : nullptr;
    if(stats) ++stats->region_searches;
    try {
        if(sqjit_backend_loop_find_region(proto, region.header, &region.start, &region.end, &region.exit)) {
            jit->_loop_regions.push_back(region);
            return true;
        }
        if(ctx.collect_stats) ++ctx.Diagnostics().total.loop_find_failures;
        if(stats) ++stats->find_failures;
        sqjit_loop_reject_header(jit, region.header);
    } catch(const std::bad_alloc &) {
        // Region analysis and its cache are optional during VM execution.
    }
    return false;
}

#if SQJIT_HAS_EXTERNAL_NATIVE
// The private ARM loop keeps an undo entry per distinct array index. Defer
// entry on long sweeps, leaving the tail and later short calls eligible. A
// store to a repeated key (e.g. i % width) does not have this cost profile.
static bool streaming_array_store(SQFunctionProto *proto, const SQJitProto::LoopRegion &r,
    const SQObjectPtr *frame)
{
    if(r.end < r.header + 2) return false;
    const auto &cmp = proto->_instructions[r.header], &inc = proto->_instructions[r.end - 1];
    if(cmp.op != _OP_JCMP || cmp._arg3 != CMP_L || cmp._arg0 >= proto->_stacksize ||
        cmp._arg2 >= proto->_stacksize || (inc.op != _OP_INCL && inc.op != _OP_PINCL) ||
        inc._arg1 != cmp._arg2 || inc._arg3 != 1) return false;
    bool streams = false;
    for(SQInteger ip = r.header + 1; ip < r.end - 1; ++ip) {
        const auto &i = proto->_instructions[ip];
        const auto f = sq_bytecode_facts(i, ip, proto->_stacksize);
        if(!f.valid || !f.fallthrough || f.target >= 0 || f.writes.test(cmp._arg2)) return false;
        if(i.op == _OP_SET && i._arg2 == cmp._arg2 && sq_type(frame[i._arg1]) == OT_ARRAY)
            streams = true;
    }
    return streams;
}
#endif

#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
// Recognize straight-line i < bound loops with a single unit increment before
// the backedge. At a hot header we can defer OSR for a short observed range
// and still compile the very next invocation with enough work left to pay for it.
static bool short_counted_loop(SQFunctionProto *proto, const SQJitProto::LoopRegion &r,
    const SQObjectPtr *frame)
{
    if(r.start != r.header || r.end < r.header + 2) return false;
    const SQInstruction &cmp = proto->_instructions[r.header];
    if(cmp.op != _OP_JCMP || cmp._arg3 != CMP_L || cmp._arg0 == cmp._arg2 ||
        cmp._arg0 >= proto->_stacksize || cmp._arg2 >= proto->_stacksize ||
        !SQJitProto::ShortIntegerRange(frame[cmp._arg2], frame[cmp._arg0])) return false;
    bool incremented = false;
    for(SQInteger ip = r.header + 1; ip < r.end; ++ip) {
        const auto &i = proto->_instructions[ip];
        const SQBytecodeFacts f = sq_bytecode_facts(i, ip, proto->_stacksize);
        if(!f.valid || !f.fallthrough || f.target >= 0 || f.writes.test(cmp._arg0)) return false;
        if(!f.writes.test(cmp._arg2)) continue;
        // ARM also benefits when a post-increment feeds a later array
        // access. Keep the x64 transition policy at the final increment.
        if(SQJIT_HAS_X64_NATIVE && ip != r.end - 1) return false;
        if(incremented || (i.op != _OP_INCL && i.op != _OP_PINCL) ||
            i._arg1 != cmp._arg2 || i._arg3 != 1 ||
            (i.op == _OP_PINCL && i._arg0 == cmp._arg2)) return false;
        incremented = true;
    }
    return incremented;
}
#endif

bool sqjit_try_execute_current_loop(SQVM *v, SQInteger header_ip, bool *error)
{
    if(error) *error = false;
    if(!v) { return false; }
    SQJitContext &ctx = sqjit_context(v->_sharedstate);
#if !SQJIT_HAS_X64_NATIVE && !SQJIT_HAS_EXTERNAL_NATIVE && !defined(SQJIT_BACKEND_LLVM)
    (void)v;
    (void)header_ip;
    return false;
#else
    if(!ctx.enabled || !v->ci || v->_debughook) {
        return false;
    }
    ctx.loop_tick++;
    if(ctx.collect_stats) {
        ctx.Diagnostics().total.loop_try_attempts++;
    }

    SQClosure *closure = _closure(v->ci->_closure);
    SQFunctionProto *proto = closure->_function;
    if(!proto || proto->_bgenerator || header_ip < 0 || header_ip >= proto->_ninstructions) {
        return false;
    }
    if(ctx.collect_stats) {
        SQJitDiagLoopStats *entry = sqjit_diag_get_loop(proto, header_ip);
        if(entry) {
            entry->try_attempts++;
        }
    }

    SQJitProto::LoopRegion region{header_ip, -1, -1, -1};
    SQJitProto *jit = proto->_jit ? proto->_jit : sqjit_ensure_proto(proto);
    if(!jit) return false;
    // A precise exit must execute the failing bytecode's remaining effects.
    if(jit->_entry && jit->_entry->_requires_vm_frame) return false;
    if(jit->RejectedLoop(header_ip)) return false;
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
    SQJitLoopState *loop = jit->_first_loop.header == header_ip ? &jit->_first_loop : jit->FindLoop(header_ip);
#else
    SQJitLoopState *loop = &jit->_first_loop;
    if(loop->code.Entry() && loop->header != header_ip) return false;
#endif
    // A healthy installed loop pays no policy lookup on its next entry.
    if(loop && loop->header == header_ip && loop->backoff_until > ctx.loop_tick &&
        sqjit_loop_backoff_active(proto, loop, header_ip)) return false;

    if(!loop || !loop->code.Entry()) {
        if(loop && loop->fail_count > 0 && loop->header == header_ip) return false;
        if(!sqjit_find_loop_region(proto, ctx, region)) return false;
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
        if(!loop) loop = jit->AddLoop(header_ip);
        if(!loop) return false;
#endif
        if(loop->hot_count < ctx.threshold) ++loop->hot_count;
        if(loop->hot_count < ctx.threshold) {
            return false;
        }
        // Bounded byte operations can use native code even on the short
        // ranges normally deferred by the general loop compiler.
        const bool byte_loop = sqjit_compile_byte_fold(proto, region, loop->code) ||
                               sqjit_compile_byte_pack(proto, region, loop->code) ||
                               sqjit_compile_byte_search(proto, region, loop->code);
#if SQJIT_HAS_EXTERNAL_NATIVE
        if(ctx.threshold > 1 && !SQJitProto::HasHeader(jit->_streaming_store_headers, header_ip)) {
            const SQObjectPtr *frame = v->Registers();
            if(streaming_array_store(proto, region, frame)) {
                SQJitProto::MarkHeader(jit->_streaming_store_headers, header_ip);
                const auto &cmp = proto->_instructions[header_ip];
                if(SQJitProto::LongStoreRange(frame[cmp._arg2], frame[cmp._arg0])) return false;
            }
        }
#endif
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
        if(!byte_loop && ctx.threshold > 1 && !SQJitProto::HasHeader(jit->_short_counted_headers, header_ip) &&
            short_counted_loop(proto, region, v->Registers())) {
            SQJitProto::MarkHeader(jit->_short_counted_headers, header_ip);
            return false;
        }
#endif
        if(ctx.trace) {
            scprintf(_SC("[sqjit] hot loop in proto '%s' reached JIT threshold at ip %d\n"),
                sqjit_diag_proto_name(proto), (SQInt32)header_ip);
        }
        if(ctx.collect_stats) {
            ctx.Diagnostics().total.loop_compile_attempts++;
            SQJitDiagLoopStats *entry = sqjit_diag_get_loop(proto, header_ip);
            if(entry) {
                entry->compile_attempts++;
            }
        }
        SQJitCompileResult result;
        {
            SQJitCompileTimer timer(ctx, ctx.loop_timing);
            result = byte_loop ? SQJitCompileResult::Success(SQ_JIT_BACKEND_CPP) :
                sqjit_backend_compile_loop(proto,
                v->Registers(), closure, region.start, header_ip, region.end, region.exit, jit, &loop->code);
        }
        if(ctx.collect_stats) {
            SQJitDiagLoopStats *entry = sqjit_diag_get_loop(proto, header_ip);
            if(entry) entry->compile_result = result;
        }
        if(!result) {
            sqjit_diag_record_reject(proto, result);
            loop->fail_count++;
            loop->header = header_ip;
            loop->exit = region.exit;
            sqjit_loop_reject_header(jit, header_ip);
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
            if(result.category != SQ_JIT_REJECT_INVALID_BYTECODE)
                note_callback_target(proto, v->Registers(), *loop, region);
#endif
            if(ctx.trace) {
                scprintf(_SC("[sqjit] loop in proto '%s' at ip %d is not native eligible\n"),
                    sqjit_diag_proto_name(proto), (SQInt32)header_ip);
            }
            if(ctx.collect_stats) {
                ctx.Diagnostics().total.loop_compile_failures++;
                SQJitDiagLoopStats *entry = sqjit_diag_get_loop(proto, header_ip);
                if(entry) {
                    entry->compile_failures++;
                }
            }
            return false;
        }
        loop->header = header_ip;
        loop->exit = region.exit;
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
        note_callback_target(proto, v->Registers(), *loop, region);
#endif
        jit->_version++;
        if(ctx.collect_stats) {
            ctx.Diagnostics().total.loop_compile_successes++;
            SQJitDiagLoopStats *entry = sqjit_diag_get_loop(proto, header_ip);
            if(entry) {
                entry->compile_successes++;
            }
        }
        if(ctx.trace) {
            scprintf(_SC("[sqjit] compiled native loop in proto '%s' ip %d..%d\n"),
                sqjit_diag_proto_name(proto), (SQInt32)header_ip, (SQInt32)region.end);
        }
    }

    SQInteger next_ip = header_ip;
    auto execute = [&](SQJitCode &code) -> SQInteger {
        if(ctx.collect_stats) {
            ctx.Diagnostics().total.loop_exec_attempts++;
            SQJitDiagLoopStats *entry = sqjit_diag_get_loop(proto, header_ip);
            if(entry) entry->exec_attempts++;
        }
        next_ip = header_ip;
        SQJitNativeLoopFn fn = (SQJitNativeLoopFn)code.Entry();
        SQInteger status;
        { SQJitExecutionScope execution(ctx, v);
          status = fn(v->Registers(), &next_ip, closure); }
        if(status != SQ_JIT_NATIVE_RETURNED && ctx.collect_stats) {
            ctx.Diagnostics().total.loop_exec_guard_failures++;
            SQJitDiagLoopStats *entry = sqjit_diag_get_loop(proto, header_ip);
            if(entry) entry->exec_guard_failures++;
        }
        return status;
    };
#if SQJIT_HAS_EXTERNAL_NATIVE
    // Retry only a rolled-back guard failure, never a committed side exit.
    const bool adapt = ctx.precise_exits;
    bool alternate = adapt && loop->alternate_code.Entry() && loop->prefer_alternate;
    SQInteger status = execute(alternate ? loop->alternate_code : loop->code);
    if(status == SQ_JIT_NATIVE_GUARD_FAILED && adapt) {
        if(loop->alternate_code.Entry()) {
            alternate = !alternate;
            status = execute(alternate ? loop->alternate_code : loop->code);
        }
        else if(loop->has_succeeded && !loop->alternate_attempted) {
            // One extra compilation after demonstrated success, never an
            // unbounded recompile loop on unsupported inputs or allocation failure.
            loop->alternate_attempted = true;
            if(sqjit_find_loop_region(proto, ctx, region)) {
                if(ctx.collect_stats) {
                    ctx.Diagnostics().total.loop_compile_attempts++;
                    SQJitDiagLoopStats *entry = sqjit_diag_get_loop(proto,header_ip);
                    if(entry) entry->compile_attempts++;
                }
                SQJitCompileResult result = {false,true,SQ_JIT_BACKEND_AARCH64,
                    SQ_JIT_REJECT_RESOURCE,-1,"alternate loop allocation failed"};
                try {
                    SQJitCompileTimer timer(ctx, ctx.loop_timing);
                    result = sqjit_backend_compile_loop(proto,
                        v->Registers(),closure,region.start,header_ip,region.end,region.exit,jit,
                        &loop->alternate_code);
                }
                catch(const std::bad_alloc &) {
                    // Optional recompilation must not turn a replayable guard
                    // into an allocation exception. This mapping has never run;
                    // cleanup also covers failure while retaining dependencies.
                    loop->alternate_code.Reset();
                }
                if(ctx.collect_stats) {
                    SQJitDiagLoopStats *entry = sqjit_diag_get_loop(proto,header_ip);
                    if(result) {
                        ctx.Diagnostics().total.loop_compile_successes++;
                        if(entry) entry->compile_successes++;
                    }
                    else {
                        ctx.Diagnostics().total.loop_compile_failures++;
                        if(entry) entry->compile_failures++;
                    }
                }
                if(result) {
                    ++jit->_version;
                    alternate = true;
                    status = execute(loop->alternate_code);
                    if(ctx.trace) scprintf(_SC("[sqjit] compiled alternate loop in proto '%s' at ip %d\n"),
                        sqjit_diag_proto_name(proto),(SQInt32)header_ip);
                }
                else sqjit_diag_record_reject(proto,result);
            }
        }
    }
#else
    SQInteger status = execute(loop->code);
#endif
    if(status == SQ_JIT_NATIVE_SIDE_EXIT) {
        // Canonical-slot loops commit each completed instruction. Resume the
        // failing instruction rather than replaying earlier heap writes.
        if(next_ip < 0 || next_ip >= proto->_ninstructions) {
            v->Raise_Error(_SC("invalid native loop side exit"));
            if(error) *error = true;
            return false;
        }
        v->ci->_ip = &proto->_instructions[next_ip];
        if(ctx.collect_stats) {
            ctx.Diagnostics().total.loop_exec_side_exits++;
            if(auto *entry = sqjit_diag_get_loop(proto, header_ip)) entry->exec_side_exits++;
        }
        sqjit_loop_note_guard_fail(proto,loop,header_ip);
        // A guard at the header must execute in the interpreter once; otherwise
        // immediately reentering this same failing native header cannot progress.
        if(loop->backoff_until < ctx.loop_tick + 2)
            loop->backoff_until = ctx.loop_tick + 2;
        return true;
    }
    if(status == SQ_JIT_NATIVE_ERROR) {
        if(error) *error = true;
        return false;
    }
    if(status != SQ_JIT_NATIVE_RETURNED) {
        if(status == SQ_JIT_NATIVE_GUARD_FAILED) sqjit_loop_note_guard_fail(proto,loop,header_ip);
        return false;
    }
    if(next_ip < 0 || next_ip >= proto->_ninstructions) return false;
    loop->has_succeeded = true;
#if SQJIT_HAS_EXTERNAL_NATIVE
    loop->prefer_alternate = alternate;
#endif

    v->ci->_ip = &proto->_instructions[next_ip];
    if(ctx.collect_stats) {
        ctx.Diagnostics().total.loop_exec_successes++;
        SQJitDiagLoopStats *entry = sqjit_diag_get_loop(proto, header_ip);
        if(entry) {
            entry->exec_successes++;
        }
    }
    if(loop->guard_fail_count || loop->backoff_until || loop->backoff_delay)
        sqjit_loop_note_success(loop);
#if SQJIT_HAS_X64_NATIVE
    // A checked iteration can publish its backedge before the natural exit.
    // Let the VM run at that entry once, including normal call warmup, before
    // trying the scalar loop again with the newly published slots.
    if(next_ip != loop->exit) loop->backoff_until = ctx.loop_tick + 2;
#endif
    if(ctx.trace && !loop->trace_executed) {
        loop->trace_executed = true;
        scprintf(_SC("[sqjit] executed native loop in proto '%s' at ip %d\n"),
            sqjit_diag_proto_name(proto), (SQInt32)header_ip);
    }
    return true;
#endif
}

#if SQJIT_HAS_X64_NATIVE
void sqjit_try_initializer(SQVM *v, SQFunctionProto *proto, SQObjectPtr &outres)
{
    SQJitProto *jit = proto->_jit;
    if(jit && (jit->_eligibility == SQ_JIT_NEVER ||
        (jit->_entry && jit->_entry->_frame_return != -1))) return;
    sqjit_on_function_enter(v, proto);
    jit = proto->_jit;
    // Only a proven, non-throwing void initializer may complete this frame.
    // Other constructors continue at their original bytecode entry.
    if(jit && jit->_entry && jit->_entry->_frame_return == -1)
        sqjit_try_execute_current(v, outres);
}
#endif

SQJitExecResult sqjit_try_execute_current(SQVM *v, SQObjectPtr &outres)
{
    if(!v) { return SQ_JIT_EXEC_NOT_EXECUTED; }
    SQJitContext &ctx = sqjit_context(v->_sharedstate);
    if(!ctx.enabled || !v->ci || v->_debughook) {
        return SQ_JIT_EXEC_NOT_EXECUTED;
    }
    ctx.proto_tick++;
    if(ctx.collect_stats) {
        ctx.Diagnostics().total.proto_exec_attempts++;
    }

    SQClosure *closure = _closure(v->ci->_closure);
    SQFunctionProto *proto = closure->_function;
    if(ctx.collect_stats && proto) {
        SQJitDiagProtoStats *entry = sqjit_diag_get_proto(proto);
        if(entry) {
            entry->exec_attempts++;
        }
    }
    if(!proto || !proto->_jit || !proto->_jit->_entry) {
        return SQ_JIT_EXEC_NOT_EXECUTED;
    }
    if(sqjit_proto_backoff_active(proto, proto->_jit)) {
        return SQ_JIT_EXEC_NOT_EXECUTED;
    }

    SQJitNative *native = proto->_jit->_entry;
    if(!native || native->_ninstructions != proto->_ninstructions || !native->_code.Entry()) {
        return SQ_JIT_EXEC_NOT_EXECUTED;
    }

    if(native->DirectOnly()) return SQ_JIT_EXEC_NOT_EXECUTED;
    SQObjectPtr *stack = v->Registers();
    if(!sqjit_native_call_fits_stack(v, stack,
        native->_stack_storage_slots < 0 ? proto->_stacksize : native->_stack_storage_slots,
        native->_stack_live_slots) || !sqjit_native_precheck(native, stack)) {
        return SQ_JIT_EXEC_NOT_EXECUTED;
    }
    SQJitNativeObjectFn fn = (SQJitNativeObjectFn)native->_code.Entry();
    SQObjectPtr result;
    SQInteger status;
    const SQInteger frame_depth = v->_callsstacksize, frame_base = v->_stackbase;
    { SQJitExecutionScope execution(ctx, v); status = fn(stack, &result, closure); }
    if(status == SQ_JIT_NATIVE_ERROR) {
        return SQ_JIT_EXEC_ERROR;
    }
    if(status == SQ_JIT_NATIVE_SUSPENDED) {
        if(ctx.trace)
            scprintf(_SC("[sqjit] suspended native proto '%s'\n"), sqjit_diag_proto_name(proto));
        outres = result;
        return SQ_JIT_EXEC_ROOT_RETURNED;
    }
    if(status == SQ_JIT_NATIVE_SIDE_EXIT) {
        // Support inlined-callee frame reconstruction (-2): callee frame(s) are already pushed on v->ci.
        if(native->_general_tier && sq_type(result) == OT_INTEGER && _integer(result) == -2 &&
           v->ci && v->_callsstacksize >= frame_depth) {
            if(ctx.collect_stats) {
                ctx.Diagnostics().total.proto_exec_side_exits++;
                SQJitDiagProtoStats *entry = sqjit_diag_get_proto(proto);
                if(entry) entry->exec_side_exits++;
            }
            if(ctx.trace) {
            const SQChar *src = sq_type(proto->_sourcename) == OT_STRING ? _stringval(proto->_sourcename) : _SC("?");
            scprintf(_SC("[sqjit] side-exit proto '%s' (%s) ip %lld (count=%lld, gen=%lld, fb_ver=%lld/%lld)\n"),
                sqjit_diag_proto_name(proto), src,
                (long long)_integer(result),
                (long long)(proto->_jit->_side_exit_count + 1),
                (long long)proto->_jit->_compile_gen,
                (long long)(proto->_jit->_feedback ? proto->_jit->_feedback->version : -1),
                (long long)proto->_jit->_compiled_fb_version);
        }
            // Resuming a specialized scan or append does not by itself
            // give the caller new information. Retry if its own feedback
            // widens, as for an ordinary side exit.
            bool retry_inline = true;
            if(v->_callsstacksize == frame_depth + 1 && sq_type(v->ci->_closure) == OT_CLOSURE) {
                auto *callee = _closure(v->ci->_closure)->_function;
                if(callee && callee->_jit && callee->_jit->_entry) {
                    auto kind = callee->_jit->_entry->_native_kind;
                    retry_inline = kind != SQ_JIT_NATIVE_BYTE_SCAN && kind != SQ_JIT_NATIVE_APPEND_LITERAL;
                }
            }
            sqjit_record_side_exit(proto, retry_inline);
            if(proto->_jit->_compile_gen >= 4) {
                sqjit_proto_note_guard_fail(proto, proto->_jit);
            }
            return SQ_JIT_EXEC_RESUMED;
        }
        // A native exit has committed effects. An invalid continuation is an
        // execution error, never an invitation to replay from the beginning.
        if(!native->_requires_vm_frame || native->_scalarized || native->_object_plan ||
            sq_type(result) != OT_INTEGER || _integer(result) < 0 ||
            _integer(result) >= proto->_ninstructions || !v->ci ||
            v->_callsstacksize != frame_depth || v->_stackbase != frame_base ||
            sq_type(v->ci->_closure) != OT_CLOSURE || _closure(v->ci->_closure) != closure) {
            v->Raise_Error(_SC("invalid native side exit"));
            return SQ_JIT_EXEC_ERROR;
        }
        v->ci->_ip = &proto->_instructions[_integer(result)];
        if(ctx.collect_stats) {
            ctx.Diagnostics().total.proto_exec_side_exits++;
            SQJitDiagProtoStats *entry = sqjit_diag_get_proto(proto);
            if(entry) entry->exec_side_exits++;
        }
        if(ctx.trace) {
            const SQChar *src = sq_type(proto->_sourcename) == OT_STRING ? _stringval(proto->_sourcename) : _SC("?");
            SQInteger line = proto->GetLine(&proto->_instructions[_integer(result)]);
            scprintf(_SC("[sqjit] side-exit proto '%s' (%s:%lld) ip %lld op=%d (count=%lld, gen=%lld, fb_ver=%lld/%lld)\n"),
                sqjit_diag_proto_name(proto), src, (long long)line,
                (long long)_integer(result), (int)proto->_instructions[_integer(result)].op,
                (long long)(proto->_jit->_side_exit_count + 1),
                (long long)proto->_jit->_compile_gen,
                (long long)(proto->_jit->_feedback ? proto->_jit->_feedback->version : -1),
                (long long)proto->_jit->_compiled_fb_version);
        }
        sqjit_record_side_exit(proto, false);
        if(!native->_general_tier || proto->_jit->_compile_gen >= 4) {
            sqjit_proto_note_guard_fail(proto, proto->_jit);
        }
        return SQ_JIT_EXEC_RESUMED;
    }
    if(status == SQ_JIT_NATIVE_GUARD_FAILED) {
        if(ctx.collect_stats) {
            ctx.Diagnostics().total.proto_exec_guard_failures++;
            SQJitDiagProtoStats *entry = sqjit_diag_get_proto(proto);
            if(entry) {
                entry->exec_guard_failures++;
            }
        }
        sqjit_proto_note_guard_fail(proto, proto->_jit);
        return SQ_JIT_EXEC_NOT_EXECUTED;
    }
    if(status != SQ_JIT_NATIVE_RETURNED) {
        return SQ_JIT_EXEC_ERROR;
    }
    if(proto->_jit && proto->_jit->_side_exit_count > 0) {
        proto->_jit->_side_exit_count--;
    }
    SQInteger return_slot = 0;
    if(!v->ci->_root && v->ci->_target == -1) {
        return_slot = -1;
    } else {
#if SQJIT_HAS_X64_NATIVE
        if(native->_frame_return != SQJitNative::PRIVATE_RESULT)
            return_slot = native->_frame_return;
        else
#endif
        {
            if(v->_openouters) v->CloseOuters(v->Registers());
            v->Registers()[0] = result;
        }
    }
    if(v->Return(return_slot < 0 ? 0xff : 1, return_slot, v->temp_reg)) {
        _Swap(outres, v->temp_reg);
        if(ctx.trace && !native->_native_trace_executed) {
            native->_native_trace_executed = true;
            scprintf(_SC("[sqjit] executed native proto '%s' as root\n"), sqjit_diag_proto_name(proto));
        }
        if(ctx.collect_stats) {
            ctx.Diagnostics().total.proto_exec_successes++;
            SQJitDiagProtoStats *entry = sqjit_diag_get_proto(proto);
            if(entry) {
                entry->exec_successes++;
            }
        }
        sqjit_proto_note_success(proto->_jit);
        return SQ_JIT_EXEC_ROOT_RETURNED;
    }
    if(ctx.trace && !native->_native_trace_executed) {
        native->_native_trace_executed = true;
        scprintf(_SC("[sqjit] executed native proto '%s'\n"), sqjit_diag_proto_name(proto));
    }
    if(ctx.collect_stats) {
        ctx.Diagnostics().total.proto_exec_successes++;
        SQJitDiagProtoStats *entry = sqjit_diag_get_proto(proto);
        if(entry) {
            entry->exec_successes++;
        }
    }
    sqjit_proto_note_success(proto->_jit);
    return SQ_JIT_EXEC_FRAME_RETURNED;
}

void sqjit_release_proto(SQFunctionProto *proto)
{
    if(!proto) return;
    sqjit_diag_forget_proto(proto);
    if(proto->_jit) {
        SQJitProto *jit = proto->_jit;
        proto->_jit = NULL;
        jit->~SQJitProto();
        sq_vm_free(jit, sizeof(SQJitProto));
    }
}
