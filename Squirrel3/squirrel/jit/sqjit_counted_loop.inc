// Counted loops share one native entry. Try the straight-line record
// compiler first, then the graph compiler for branches and nested loops.
// Different callbacks can use different plans at the same loop header.
namespace {

struct CountedLoopHub {
    enum {
        MaxVariants = 8,
        MaxAttempted = 16,
        MaxAttemptsPerCallback = 2,
        RetryDelayTicks = 4
    };

    // Include every live-in closure, even one moved to a local before the
    // loop. Weak references distinguish expired closures from reused addresses.
    struct CallbackKey {
        std::vector<SQObjectPtr> refs;

        void capture(const std::vector<int> &slots, SQObjectPtr *stack) {
            refs.reserve(slots.size());
            for(int slot : slots)
                refs.emplace_back(_closure(stack[slot])->GetWeakRef(OT_CLOSURE));
        }

        bool matches(const std::vector<int> &slots, SQObjectPtr *stack) const {
            if(refs.size() != slots.size()) return false;
            for(size_t i = 0; i < slots.size(); ++i) {
                const auto &val = stack[slots[i]];
                const auto &target = _weakref(refs[i])->_obj;
                if(sq_type(val) != OT_CLOSURE || sq_type(target) != OT_CLOSURE ||
                   _closure(target) != _closure(val)) return false;
            }
            return true;
        }
    };

    struct Variant {
        CallbackKey key;
        std::unique_ptr<RecordLoop> record;
        std::unique_ptr<GraphLoop> graph;

        std::vector<int> callbackSlots() const {
            return record ? record->callbackSlots() : graph->callbackSlots();
        }
        bool preferLoopEntry() const {
            // The ARM whole-function emitter can keep private graphs in its
            // arena. A linked record loop can also specialise every receiver
            // in a method tree, avoiding repeated dynamic dispatch.
            // An ARM record loop can also resolve a whole column of table
            // slots once, avoiding repeated hash probes on each iteration.
            if(record) return record->linked || (SQJIT_HAS_EXTERNAL_NATIVE && record->tableAccess);
            return SQJIT_HAS_X64_NATIVE && graph != nullptr;
        }
        SQInteger execute(SQVM *vm, SQObjectPtr *stack, SQInteger *next, SQJitContext &ctx) {
            if(record) return record->execute(vm, stack, next, ctx);
            return graph->execute(vm, stack, next, ctx);
        }
    };

    struct Attempt {
        CallbackKey key;
        int tries = 0;
        SQUnsignedInteger nextTick = 0;
    };

    SQFunctionProto *root;
    int header, exit;
    std::vector<int> callbackSlots;
    bool graphCandidate = false;
    SQJitCode *ownerCode = nullptr; // Owns this hub and outlives it (non-movable SQJitCode)
    SQJitCode entry;
    std::vector<Variant> variants;
    std::vector<Attempt> attempted;

    CountedLoopHub(SQFunctionProto *p, int h, int e, bool graphCand, SQJitCode *owner)
        : root(p), header(h), exit(e), graphCandidate(graphCand), ownerCode(owner) {}

    bool buildVariant(SQObjectPtr *stack, SQClosure *closure, const SQBytecodeAnalysis &analysis,
                      Variant &out, bool isVariant, SQJitContext &ctx) {
        std::unique_ptr<RecordLoop> rec(new RecordLoop(root, header, exit));
        if(rec->build(stack, analysis)) {
            auto slots = rec->callbackSlots();
            if(isVariant && slots != callbackSlots) return false;
            if(ctx.trace) {
                if(isVariant && rec->callbackTarget())
                    scprintf(_SC("[sqjit] record loop %s variant %s ops=%d calls=%d\n"),
                             sqjit_diag_proto_name(root),
                             sqjit_diag_proto_name(rec->callbackTarget()->_function),
                             rec->ops, rec->calls);
                else
                    scprintf(_SC("[sqjit] record loop %s ops=%d calls=%d\n"),
                             sqjit_diag_proto_name(root), rec->ops, rec->calls);
            }
            out.key.capture(slots, stack);
            out.record = std::move(rec);
            return true;
        }
        if(!graphCandidate) return false;
        std::unique_ptr<GraphLoop> gr(new GraphLoop(root, header, exit));
        if(gr->build(stack, closure, analysis)) {
            auto slots = gr->callbackSlots();
            if(isVariant && slots != callbackSlots) return false;
            if(ctx.trace) {
                if(isVariant && gr->callbackTarget())
                    scprintf(_SC("[sqjit] graph loop %s variant %s units=%d ptrWrites=%d tables=%d alloc=%d reuse=%d bytes=%d\n"),
                             sqjit_diag_proto_name(root),
                             sqjit_diag_proto_name(gr->callbackTarget()->_function),
                             (int)gr->units.size(), (int)gr->hasPtrWrites, (int)gr->hasTableOps,
                             (int)gr->hasAlloc, gr->reuseCount, gr->bodyBytes);
                else
                    scprintf(_SC("[sqjit] graph loop %s units=%d ptrWrites=%d tables=%d alloc=%d reuse=%d bytes=%d\n"),
                             sqjit_diag_proto_name(root),
                             (int)gr->units.size(), (int)gr->hasPtrWrites, (int)gr->hasTableOps,
                             (int)gr->hasAlloc, gr->reuseCount, gr->bodyBytes);
            }
            out.key.capture(slots, stack);
            out.graph = std::move(gr);
            return true;
        }
        return false;
    }

    // Retry once after the interpreter has had time to populate empty
    // containers or lock the classes of newly constructed objects.
    Variant *select(SQObjectPtr *stack, SQClosure *closure, SQJitContext &ctx) {
        if(callbackSlots.empty()) return variants.empty() ? nullptr : &variants[0];
        for(int sl : callbackSlots)
            if(sq_type(stack[sl]) != OT_CLOSURE) return nullptr;
        for(auto &v : variants)
            if(v.key.matches(callbackSlots, stack)) return &v;
        if(variants.size() >= MaxVariants) return nullptr;
        Attempt *att = nullptr;
        for(auto &a : attempted)
            if(a.key.matches(callbackSlots, stack)) { att = &a; break; }
        if(att) {
            if(att->tries >= MaxAttemptsPerCallback || ctx.loop_tick < att->nextTick) return nullptr;
        } else if(attempted.size() >= MaxAttempted) {
            return nullptr;
        }
        SQJitCompileTimer timer(ctx, ctx.loop_timing);
        try {
            if(!att) {
                Attempt a;
                a.key.capture(callbackSlots, stack);
                attempted.push_back(std::move(a));
                att = &attempted.back();
            }
            ++att->tries;
            att->nextTick = ctx.loop_tick + RetryDelayTicks;
            SQBytecodeAnalysis analysis;
            if(!analysis.Build(root->_instructions, root->_ninstructions, root->_stacksize)) return nullptr;
            Variant v;
            if(!buildVariant(stack, closure, analysis, v, true, ctx)) return nullptr;
            if(ownerCode && v.preferLoopEntry()) ownerCode->prefer_loop_entry = true;
            variants.push_back(std::move(v));
            return &variants.back();
        } catch(const std::bad_alloc &) {
            return nullptr;
        }
    }

    static SQInteger run(SQObjectPtr *stack, SQInteger *next, SQClosure *closure, CountedLoopHub *hub) {
        if(!stack || !next || !closure || closure->_function != hub->root) return SQ_JIT_NATIVE_GUARD_FAILED;
        auto &ctx = sqjit_context(hub->root->_sharedstate);
        auto *vm = ctx.active_vm;
        if(!graph_frame_matches(hub->root, closure, stack, ctx, vm))
            return SQ_JIT_NATIVE_GUARD_FAILED;
        Variant *v = hub->select(stack, closure, ctx);
        if(!v) return SQ_JIT_NATIVE_GUARD_FAILED;
        return v->execute(vm, stack, next, ctx);
    }
};

bool compile_counted_loop(SQFunctionProto *p, SQObjectPtr *stack, SQClosure *closure,
                          int start, int header, int end, int exit, SQJitCode &code,
                          const SQBytecodeAnalysis &analysis)
{
    if(sizeof(SQInteger) != 8 || start != header || end + 1 != exit ||
       p->_instructions[header].op != _OP_JCMP || analysis.facts[header].target != exit ||
       p->_instructions[end].op != _OP_JMP || analysis.facts[end].target != header)
        return false;
    bool recordCandidate = false, graphCandidate = false;
    bool hasLiveClosure = false;
    for(int k = 0; k < p->_stacksize; ++k)
        if(analysis.live_in[header].test(k) && sq_type(stack[k]) == OT_CLOSURE) hasLiveClosure = true;
    for(int i = header + 1; i < end; ++i) {
        auto &op = p->_instructions[i];
        if(op.op == _OP_CALL && hasLiveClosure) {
            recordCandidate = true;
            graphCandidate = true;
        }
        if(op.op == _OP_PREPCALLK) {
            recordCandidate = true;
            graphCandidate = true;
        }
        if(op.op == _OP_SET || op.op == _OP_COMPARITH || op.op == _OP_INC || op.op == _OP_PINC)
            recordCandidate = true;
    }
    if(!recordCandidate) return false;
    try {
        auto &ctx = sqjit_context(p->_sharedstate);
        std::unique_ptr<CountedLoopHub> hub(new CountedLoopHub(p, header, exit, graphCandidate, &code));
        CountedLoopHub::Variant first;
        if(!hub->buildVariant(stack, closure, analysis, first, false, ctx)) return false;
        hub->callbackSlots = first.callbackSlots();
        const bool prefer = first.preferLoopEntry();
        hub->variants.push_back(std::move(first));
        // Append the hub as argument four, then tail-call the checked entry.
#if SQJIT_HAS_X64_NATIVE
        unsigned char stub[] = {SQJIT_ABI_WIN64 ? 0x49 : 0x48, 0xb9, 0, 0, 0, 0, 0, 0, 0, 0,
                                0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xe0};
        uintptr_t ptr = (uintptr_t)hub.get(), fn = (uintptr_t)CountedLoopHub::run;
        memcpy(stub + 2, &ptr, 8);
        memcpy(stub + 12, &fn, 8);
        if(!hub->entry.Install(stub, sizeof(stub))) return false;
#else
        SQJitA64Buffer stub = {};
        if(!sqjit_a64_emit_mov_imm_x(&stub, 3, (SQInteger)(intptr_t)hub.get()) ||
           !sqjit_a64_emit_mov_imm_x(&stub, 16, (SQInteger)(intptr_t)CountedLoopHub::run) ||
           !sqjit_a64_emit_u32(&stub, 0xd61f0200u) || // br x16
           !hub->entry.Install(stub.bytes, stub.size)) return false;
#endif
        void *entry = hub->entry.Entry();
        code.SetExternal(entry, hub.release(), [](void *x) { delete static_cast<CountedLoopHub *>(x); });
        code.prefer_loop_entry = prefer;
        return true;
    } catch(const std::bad_alloc &) {
        return false;
    }
}

} // namespace
