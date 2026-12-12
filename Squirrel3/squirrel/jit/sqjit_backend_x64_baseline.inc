// Baseline loops keep all values in their VM slots. Entry jumps to the
// interpreter's current branch; a native backedge targets the predicate.
namespace {
enum class BaselineStep : SQInteger { Exit, Next, Jump };

// Journaled entries can be called without a callee VM frame. Every write
// must be reversible until the function has returned successfully.
template<bool journaled>
bool publish_slot(SQJitContext &ctx, SQObjectPtr &dst, const SQObject &src, bool getter = false)
{
    if(journaled) return ctx.active_logs->PublishStackWrite(&dst, src, getter);
    SQObjectPtr *drop = getter ? &ctx.active_vm->temp_reg : &dst;
    if(ISREFCOUNTED(sq_type(*drop)) && !SQJitWriteLog::CanReleaseInContext(ctx, *drop)) return false;
    *drop = src;
    if(getter) _Swap(dst, *drop);
    return true;
}

static SQObjectPtr *existing_member(const SQObjectPtr &owner, const SQObjectPtr &key)
{
    if(sq_type(owner) != OT_ARRAY) return sq_member_raw_slot(owner, key);
    if(sq_type(key) != OT_INTEGER || (SQUnsignedInteger)_integer(key) >= (SQUnsignedInteger)_array(owner)->Size())
        return nullptr;
    return &_array(owner)->_values[_integer(key)];
}

bool checked_leaf_call(SQJitContext &, SQObjectPtr *, SQInteger, const SQInstruction &, SQObjectPtr &);

template<SQOpcode op, bool journaled>
BaselineStep baseline_step(SQObjectPtr *stack, SQFunctionProto *proto, SQInteger ip)
{
    const SQInstruction &i = proto->_instructions[ip];
    SQJitContext &ctx = sqjit_context(proto->_sharedstate);
    if(op == _OP_JZ) return SQVM::IsFalse(stack[i._arg0]) ? BaselineStep::Jump : BaselineStep::Next;
    if(op == _OP_JCMP) {
        const SQObjectPtr &lhs = stack[i._arg2], &rhs = stack[i._arg0];
        SQObjectPtr result;
        if(!ctx.active_vm || !sq_isnumeric(lhs) || !sq_isnumeric(rhs) ||
            !ctx.active_vm->CMP_OP((CmpOP)i._arg3, lhs, rhs, result)) return BaselineStep::Exit;
        // The VM's integer fast path only publishes over an owning temporary.
        const bool writes_temp = sq_type(lhs) != OT_INTEGER || sq_type(rhs) != OT_INTEGER ||
            i._arg3 == CMP_3W || ISREFCOUNTED(sq_type(ctx.active_vm->temp_reg));
        if(writes_temp && !publish_slot<journaled>(ctx, ctx.active_vm->temp_reg, result))
            return BaselineStep::Exit;
        return SQVM::IsFalse(result) ? BaselineStep::Jump : BaselineStep::Next;
    }
    if(op == _OP_GET || op == _OP_GETK) {
        const SQObjectPtr &owner = stack[op == _OP_GET ? i._arg1 : i._arg2];
        const SQObjectPtr &key = op == _OP_GET ? stack[i._arg2] : proto->_literals[i._arg1];
        SQObjectPtr *member = existing_member(owner, key);
        if(!ctx.active_vm || !member) return BaselineStep::Exit;
        return publish_slot<journaled>(ctx, stack[i._arg0], _realval(*member), true) ? BaselineStep::Next : BaselineStep::Exit;
    }
    if(op == _OP_SET) {
        SQObjectPtr &owner = stack[i._arg1], &key = stack[i._arg2], &src = stack[i._arg3];
        SQObjectPtr *member = existing_member(owner, key);
        if(!member || (sq_type(owner) == OT_TABLE && _table(owner)->_jit_epoch_guard)) return BaselineStep::Exit;
        if(journaled) {
            const bool saved = sq_type(owner) == OT_ARRAY ? ctx.active_logs->RecordArray(owner, _integer(key)) :
                ctx.active_logs->RecordMember(owner, key, *member);
            if(!saved) return BaselineStep::Exit;
        } else if(i._arg0 != 0xff || !SQJitWriteLog::CanReleaseInContext(ctx, *member)) return BaselineStep::Exit;
        *member = src;
        if(i._arg0 != 0xff && i._arg0 != i._arg3 &&
            !publish_slot<journaled>(ctx, stack[i._arg0], src)) return BaselineStep::Exit;
        return BaselineStep::Next;
    }
    SQObjectPtr value;
    if(op == _OP_INCL || op == _OP_PINCL) {
        SQObjectPtr &counter = stack[i._arg1];
        if(sq_type(counter) != OT_INTEGER) return BaselineStep::Exit;
        value = (SQInteger)((SQUnsignedInteger)_integer(counter) + sqjit_signed_arg3(i));
        if(op == _OP_PINCL && !publish_slot<journaled>(ctx, stack[i._arg0], counter)) return BaselineStep::Exit;
        return publish_slot<journaled>(ctx, counter, value) ? BaselineStep::Next : BaselineStep::Exit;
    }
    if(op == _OP_PREPCALLK) {
        if(!journaled || !ctx.active_vm || sq_type(stack[i._arg2]) != OT_TABLE) return BaselineStep::Exit;
        SQObjectPtr *member = _table(stack[i._arg2])->GetRawSlot(proto->_literals[i._arg1]);
        if(!member || sq_type(*member) != OT_CLOSURE) return BaselineStep::Exit;
        // Match Get(temp_reg), receiver assignment, then the callee swap.
        if(!publish_slot<true>(ctx, ctx.active_vm->temp_reg, *member) ||
            !publish_slot<true>(ctx, stack[i._arg3], stack[i._arg2]) ||
            !ctx.active_logs->RecordStackSlot(&stack[i._arg0])) return BaselineStep::Exit;
        _Swap(stack[i._arg0], ctx.active_vm->temp_reg);
        return BaselineStep::Next;
    }
    if(op == _OP_CALL) {
        if(!journaled || !checked_leaf_call(ctx, stack, proto->_stacksize, i, value)) return BaselineStep::Exit;
        if(i._arg0 == 0xff) return BaselineStep::Next;
    } else switch(op) {
        case _OP_LOAD: return publish_slot<journaled>(ctx, stack[i._arg0], proto->_literals[i._arg1]) ? BaselineStep::Next : BaselineStep::Exit;
        case _OP_LOADBOOL: value = i._arg1 != 0; break;
        case _OP_LOADFLOAT: {
            SQFloat f; if(!sqjit_loadfloat_value(i, &f)) return BaselineStep::Exit;
            value = f; break;
        }
        case _OP_LOADINT: value = sqjit_loadint_value(i); break;
        case _OP_MOVE: return publish_slot<journaled>(ctx, stack[i._arg0], stack[i._arg1]) ? BaselineStep::Next : BaselineStep::Exit;
        case _OP_DLOAD:
            if(!journaled || !publish_slot<true>(ctx, stack[i._arg0], proto->_literals[i._arg1]) ||
                !publish_slot<true>(ctx, stack[i._arg2], proto->_literals[i._arg3])) return BaselineStep::Exit;
            return BaselineStep::Next;
        case _OP_DMOVE:
            if(!journaled || !publish_slot<true>(ctx, stack[i._arg0], stack[i._arg1]) ||
                !publish_slot<true>(ctx, stack[i._arg2], stack[i._arg3])) return BaselineStep::Exit;
            return BaselineStep::Next;
        case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD: {
            const SQObjectPtr &lhs = stack[i._arg2], &rhs = stack[i._arg1];
            if(!ctx.active_vm || !sq_isnumeric(lhs) || !sq_isnumeric(rhs)) return BaselineStep::Exit;
            if((op == _OP_DIV || op == _OP_MOD) && sq_type(lhs) == OT_INTEGER && sq_type(rhs) == OT_INTEGER &&
                (_integer(rhs) == 0 || (_integer(rhs) == -1 && _integer(lhs) == std::numeric_limits<SQInteger>::min())))
                return BaselineStep::Exit;
            const unsigned operation = op == _OP_ADD ? '+' : op == _OP_SUB ? '-' :
                op == _OP_MUL ? '*' : op == _OP_DIV ? '/' : '%';
            if(!ctx.active_vm->ARITH_OP(operation, value, lhs, rhs)) return BaselineStep::Exit;
            break;
        }
        case _OP_EQ: case _OP_NE: {
            const SQObjectPtr &rhs = i._arg3 ? proto->_literals[i._arg1] : stack[i._arg1];
            bool equal = false;
            if(!SQVM::IsEqual(stack[i._arg2], rhs, equal)) return BaselineStep::Exit;
            value = op == _OP_EQ ? equal : !equal;
            break;
        }
        default: return BaselineStep::Exit;
    }
    return publish_slot<journaled>(ctx, stack[i._arg0], value) ? BaselineStep::Next : BaselineStep::Exit;
}

using BaselineStepFn = BaselineStep (*)(SQObjectPtr *, SQFunctionProto *, SQInteger);
template<bool journaled>
BaselineStepFn baseline_step_for(SQOpcode op)
{
    switch(op) {
#define BASELINE_STEP(code) case code: return baseline_step<code, journaled>
        BASELINE_STEP(_OP_LOADBOOL); BASELINE_STEP(_OP_LOADINT); BASELINE_STEP(_OP_MOVE);
        BASELINE_STEP(_OP_GET); BASELINE_STEP(_OP_SET); BASELINE_STEP(_OP_EQ); BASELINE_STEP(_OP_NE);
        BASELINE_STEP(_OP_INCL); BASELINE_STEP(_OP_PINCL); BASELINE_STEP(_OP_JZ); BASELINE_STEP(_OP_JCMP);
        BASELINE_STEP(_OP_LOAD); BASELINE_STEP(_OP_LOADFLOAT); BASELINE_STEP(_OP_GETK);
        BASELINE_STEP(_OP_DIV); BASELINE_STEP(_OP_MOD);
        case _OP_DLOAD: return journaled ? baseline_step<_OP_DLOAD, true> : nullptr;
        case _OP_DMOVE: return journaled ? baseline_step<_OP_DMOVE, true> : nullptr;
        case _OP_PREPCALLK: return journaled ? baseline_step<_OP_PREPCALLK, true> : nullptr;
        case _OP_CALL: return journaled ? baseline_step<_OP_CALL, true> : nullptr;
        BASELINE_STEP(_OP_ADD); BASELINE_STEP(_OP_SUB); BASELINE_STEP(_OP_MUL);
#undef BASELINE_STEP
        default: return nullptr;
    }
}

bool emit_baseline_return(SQJitNativeCodeBuffer &buf)
{
    return sqjit_native_emit_pop_r13(&buf) && sqjit_native_emit_pop_r12(&buf) &&
        sqjit_native_emit_pop_abi_preserved_arg_regs(&buf) && sqjit_native_emit_pop_rbp(&buf) &&
        sqjit_native_emit_ret(&buf);
}

void baseline_return(SQObjectPtr *stack, SQInteger slot, SQObjectPtr *out)
{
    if(slot < 0) out->Null();
    else *out = stack[slot];
}

bool compile_baseline(SQFunctionProto *proto, const SQBytecodeAnalysis &analysis,
    SQInteger start, SQInteger header, SQInteger end, SQInteger exit,
    SQJitCode &code, SQJitCompileAttempt &attempt, bool journaled = false)
{
    const bool whole = header < 0;
    if(whole && !journaled) return false;
    if(!whole && ((proto->_instructions[header].op != _OP_JCMP && proto->_instructions[header].op != _OP_JZ) ||
        exit >= proto->_ninstructions || analysis.facts[header].target != exit))
        return attempt.Reject(header, SQ_JIT_REJECT_LOOP, "invalid OSR branch or continuation");
    SQJitNativeCodeBuffer buf;
    // Three pushes align the stack for helper calls on both ABIs. The
    // additional Win64 pair protects the encoder's argument staging registers.
    if(!sqjit_native_emit_push_rbp(&buf) || !sqjit_native_emit_push_abi_preserved_arg_regs(&buf) ||
        !sqjit_native_emit_push_r12(&buf) || !sqjit_native_emit_push_r13(&buf) ||
        !sqjit_native_emit_mov_r12_rsi(&buf) || !sqjit_native_emit_mov_r13_rdi(&buf)) return false;
    std::vector<SQInteger> labels(end - start + 1);
    std::vector<SQJitNativeReloc> branches;
    std::vector<SQInteger> side_exits, backedges;
    SQInteger patch;
    if(!sqjit_native_emit_jmp_placeholder(&buf, &patch)) return false;
    branches.push_back({patch, whole ? start : header});
    for(SQInteger ip = start; ip <= end; ++ip) {
        const SQInstruction &i = proto->_instructions[ip];
        SQOpcode op = (SQOpcode)i.op;
        labels[ip - start] = buf.size;
        if(op == _OP_PINCL && i._arg0 >= proto->_stacksize)
            return attempt.Reject(ip, SQ_JIT_REJECT_INVALID_BYTECODE, "invalid post-increment destination");
        if(op == _OP_JCMP && i._arg3 != CMP_L && i._arg3 != CMP_LE && i._arg3 != CMP_G &&
            i._arg3 != CMP_GE && i._arg3 != CMP_3W)
            return attempt.Reject(ip, SQ_JIT_REJECT_INVALID_BYTECODE, "invalid comparison kind");
        if(op == _OP_DLOAD && (i._arg1 < 0 || i._arg1 >= proto->_nliterals || i._arg3 >= proto->_nliterals))
            return attempt.Reject(ip, SQ_JIT_REJECT_INVALID_BYTECODE, "invalid paired literals");
        if((op == _OP_LOAD || op == _OP_GETK || op == _OP_PREPCALLK || ((op == _OP_EQ || op == _OP_NE) && i._arg3)) &&
            (i._arg1 < 0 || i._arg1 >= proto->_nliterals))
            return attempt.Reject(ip, SQ_JIT_REJECT_INVALID_BYTECODE, "invalid bytecode literal");
        if(op == _OP_RETURN && whole) {
            if(!sqjit_native_emit_mov_rdi_r13(&buf) || !sqjit_native_emit_mov_rsi_i64(&buf, i._arg0 == 0xff ? -1 : i._arg1) ||
                !sqjit_native_emit_mov_rdx_r12(&buf) || !sqjit_native_emit_mov_rax_ptr(&buf, (const void *)baseline_return) ||
                !sqjit_native_emit_call_rax(&buf) || !sqjit_native_emit_jmp_placeholder(&buf, &patch)) return false;
            branches.push_back({patch, exit});
            continue;
        }
        if(op != _OP_JMP) {
            auto step = journaled ? baseline_step_for<true>(op) : baseline_step_for<false>(op);
            if(!step) return attempt.Reject(ip, SQ_JIT_REJECT_OPCODE, "unsupported baseline loop opcode");
            // A precise exit resumes this instruction. A journaled miss rolls
            // back the activation and lets the VM restart at its original IP.
            if((!journaled && (!sqjit_native_emit_mov_rax_imm64(&buf, ip) || !sqjit_native_emit_mov_out_rax(&buf))) ||
                !sqjit_native_emit_mov_rdi_r13(&buf) || !sqjit_native_emit_mov_rsi_i64(&buf, (SQInteger)(intptr_t)proto) ||
                !sqjit_native_emit_mov_rdx_i64(&buf, ip) || !sqjit_native_emit_mov_rax_ptr(&buf, (const void *)step) ||
                !sqjit_native_emit_call_rax(&buf) || !sqjit_native_emit_test_rax_rax(&buf) ||
                !sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_E, &patch)) return false;
            side_exits.push_back(patch);
        }
        if(op == _OP_JMP || op == _OP_JZ || op == _OP_JCMP) {
            SQInteger target = analysis.facts[ip].target;
            if((target != exit || whole) && (target < start || target > end))
                return attempt.Reject(ip, SQ_JIT_REJECT_LOOP, "branch leaves the baseline loop");
            if(op == _OP_JMP) {
                if(!sqjit_native_emit_jmp_placeholder(&buf, &patch)) return false;
            } else if(!sqjit_native_emit_cmp_rax_i32(&buf, (SQInteger)BaselineStep::Jump) ||
                !sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_E, &patch)) return false;
            // Republish the VM frame after one checked iteration. The normal
            // scalar entry can now use values produced by the loop itself.
            if(journaled && !whole && target == start && ip >= header) backedges.push_back(patch);
            else branches.push_back({patch, target});
        }
    }
    if(analysis.facts[end].fallthrough && (whole || end + 1 != exit))
        return attempt.Reject(end, SQ_JIT_REJECT_LOOP, "invalid loop fallthrough");
    SQInteger completed = buf.size;
    if((!whole && (!sqjit_native_emit_mov_rax_imm64(&buf, exit) || !sqjit_native_emit_mov_out_rax(&buf))) ||
        !sqjit_native_emit_mov_eax_i32(&buf, SQ_JIT_NATIVE_RETURNED) ||
        !sqjit_native_emit_jmp_placeholder(&buf, &patch)) return false;
    SQInteger failed = buf.size;
    if(!sqjit_native_emit_mov_eax_i32(&buf, journaled ? SQ_JIT_NATIVE_GUARD_FAILED : SQ_JIT_NATIVE_SIDE_EXIT) ||
        !sqjit_native_patch_i32(&buf, patch, buf.size - patch - 4) ||
        !emit_baseline_return(buf)) return false;
    if(!backedges.empty()) {
        for(auto at : backedges)
            if(!sqjit_native_patch_i32(&buf, at, buf.size - at - 4)) return false;
        if(!sqjit_native_emit_mov_rax_imm64(&buf, start) || !sqjit_native_emit_mov_out_rax(&buf) ||
            !sqjit_native_emit_mov_eax_i32(&buf, SQ_JIT_NATIVE_RETURNED) ||
            !emit_baseline_return(buf)) return false;
    }
    for(const auto &b : branches) {
        SQInteger to = b.target_ip == exit ? completed : labels[b.target_ip - start];
        if(!sqjit_native_patch_i32(&buf, b.patch_offset, to - b.patch_offset - 4)) return false;
    }
    for(auto at : side_exits)
        if(!sqjit_native_patch_i32(&buf, at, failed - at - 4)) return false;
    return code.Install(buf.Bytes(), buf.size) ||
        attempt.Reject(-1, SQ_JIT_REJECT_RESOURCE, "unable to install baseline code");
}

bool checked_leaf_call(SQJitContext &ctx, SQObjectPtr *stack, SQInteger caller_slots,
    const SQInstruction &i, SQObjectPtr &result)
{
    if(sq_type(stack[i._arg1]) != OT_CLOSURE) return false;
    SQClosure *callee = _closure(stack[i._arg1]);
    SQFunctionProto *p = callee->_function;
    if(callee->_env || &sqjit_context(p->_sharedstate) != &ctx || i._arg3 != p->_nparameters) return false;
    SQJitProto *jit = sqjit_ensure_proto(p);
    if(!jit) return false;
    if(!jit->_checked_leaf) {
        try {
            SQJitCompileTimer timer(ctx, ctx.checked_timing);
            std::unique_ptr<SQJitCode> code(new SQJitCode);
            SQBytecodeAnalysis analysis;
            SQJitCompileAttempt attempt(p, SQ_JIT_BACKEND_X64);
            // Branch-free numeric leaves cannot invoke callbacks or capture locals.
            if(SQJitLeafPlan::Eligible(p) && analysis.Build(p->_instructions, p->_ninstructions, p->_stacksize)) {
                bool straight = true;
                for(const auto &f : analysis.facts) if(f.target >= 0) straight = false;
                if(straight && !compile_baseline(p, analysis, 0, -1, p->_ninstructions - 1,
                    p->_ninstructions, *code, attempt, true) &&
                    attempt.Finish(false).category == SQ_JIT_REJECT_RESOURCE) return false;
            }
            jit->_checked_leaf = std::move(code);
        } catch(const std::bad_alloc &) { return false; }
    }
    if(!*jit->_checked_leaf) return false;
    SQObjectPtr *args = stack + i._arg2;
    if(!sqjit_native_call_fits_stack(ctx.active_vm, args, p->_stacksize, 0) ||
        (ctx.active_vm->_openouters && ctx.active_vm->_openouters->_valptr >= args)) return false;
    for(SQInteger n = 1; n < i._arg3; ++n)
        if(!sq_isnumeric(args[n]) && sq_type(args[n]) != OT_BOOL) return false;
    const SQInteger live = std::min(p->_stacksize, caller_slots - i._arg2);
    for(SQInteger n = live; n < p->_stacksize; ++n)
        if(ISREFCOUNTED(sq_type(args[n]))) return false;

    // The callee shares the caller's argument window. Keep overlapping writes
    // in the same journal so a later caller guard can undo the entire call.
    auto fn = (SQJitNativeObjectFn)jit->_checked_leaf->Entry();
    if(fn(args, &result, callee) != SQ_JIT_NATIVE_RETURNED) return false;
    SQObjectPtr empty;
    for(SQInteger n = live; n < p->_stacksize; ++n)
        if(!ctx.active_logs->PublishStackWrite(&args[n], empty, false)) return false;
    return true;
}

SQInteger run_checked_slots(SQObjectPtr *stack, SQFunctionProto *proto, void *out,
    SQJitCode *primary, SQInteger header)
{
    SQJitContext &ctx = sqjit_context(proto->_sharedstate);
    SQVM *vm = ctx.active_vm;
    if(!vm || !vm->ci || !sqjit_native_call_fits_stack(vm, stack, proto->_stacksize, header < 0 ? proto->_nparameters : proto->_stacksize))
        return SQ_JIT_NATIVE_GUARD_FAILED;
    const uintptr_t base = (uintptr_t)vm->_stack._vals, addr = (uintptr_t)stack;
    if(addr < base || addr - base >= (uintptr_t)vm->_stack.size() * sizeof(SQObjectPtr))
        return SQ_JIT_NATIVE_GUARD_FAILED;
    const SQInteger first = (SQInteger)((addr - base) / sizeof(SQObjectPtr));
    const SQInteger live = std::min(proto->_stacksize, vm->_top - first);
    for(SQInteger n = live; n < proto->_stacksize; ++n)
        if(ISREFCOUNTED(sq_type(stack[n]))) return SQ_JIT_NATIVE_GUARD_FAILED;
    if(!primary->checked_slots) {
        // One interpreter iteration can clear an owning getter temporary.
        // A loop that already ran in scalar code only needs a second mapping
        // if the guard keeps failing.
        if(header >= 0 && proto->_jit) {
            auto *loop = proto->_jit->FindLoop(header);
            if(loop && loop->has_succeeded && loop->guard_fail_count == 0)
                return SQ_JIT_NATIVE_GUARD_FAILED;
        }
        // No C++ exception may cross the emitted code's stack frame.
        try {
            SQJitCompileTimer timer(ctx, ctx.checked_timing);
            std::unique_ptr<SQJitCode> checked(new SQJitCode);
            SQBytecodeAnalysis analysis;
            SQInteger start = 0, end = proto->_ninstructions - 1, exit = end + 1;
            SQJitCompileAttempt attempt(proto, SQ_JIT_BACKEND_X64);
            if((header < 0 || sqjit_backend_loop_find_region(proto, header, &start, &end, &exit)) &&
                analysis.Build(proto->_instructions, proto->_ninstructions, proto->_stacksize) &&
                !compile_baseline(proto, analysis, start, header, end, exit, *checked, attempt, true) &&
                attempt.Finish(false).category == SQ_JIT_REJECT_RESOURCE) return SQ_JIT_NATIVE_GUARD_FAILED;
            primary->checked_slots = std::move(checked);
        } catch(const std::bad_alloc &) { return SQ_JIT_NATIVE_GUARD_FAILED; }
    }
    auto entry = primary->checked_slots->Entry();
    if(!entry) return SQ_JIT_NATIVE_GUARD_FAILED;
    SQJitWriteLog log(65536, sq_vm_malloc, &ctx);
    SQObjectPtr result;
    SQInteger status = header < 0 ?
        ((SQJitNativeObjectFn)entry)(stack, &result, nullptr) :
        ((SQJitNativeLoopFn)entry)(stack, (SQInteger *)out, nullptr);
    if(status == SQ_JIT_NATIVE_RETURNED && header < 0) {
        // In a frameless call the physical backing store may extend past the
        // caller's top. Retire callee temporaries before returning to the VM.
        SQObjectPtr empty;
        for(SQInteger n = live; n < proto->_stacksize; ++n)
            if(!log.PublishStackWrite(&stack[n], empty, false)) {
                status = SQ_JIT_NATIVE_GUARD_FAILED;
                break;
            }
        if(status == SQ_JIT_NATIVE_RETURNED) *(SQObjectPtr *)out = result;
    }
    if(status != SQ_JIT_NATIVE_RETURNED) log.Rollback();
    return status;
}

bool emit_checked_retry(SQJitNativeCodeBuffer &buf, const std::vector<SQInteger> &misses,
    SQFunctionProto *proto, SQJitCode &code, SQInteger header)
{
    for(auto patch : misses)
        if(!sqjit_native_patch_i32(&buf, patch, buf.size - patch - 4)) return false;
    // Entry misses precede journal initialization. Body misses have already rolled back.
    return sqjit_native_emit_mov_rdi_r13(&buf) &&
        sqjit_native_emit_mov_rsi_i64(&buf, (SQInteger)(intptr_t)proto) &&
        sqjit_native_emit_mov_rdx_r12(&buf) &&
        sqjit_native_emit_mov_rcx_imm64(&buf, (SQInteger)(intptr_t)&code) &&
        sqjit_native_emit_mov_r8_i64(&buf, header) &&
        sqjit_native_emit_mov_rax_ptr(&buf, (const void *)run_checked_slots) &&
        sqjit_native_emit_call_rax(&buf) && sqjit_native_emit_mov_rsp_rbp(&buf) &&
        sqjit_native_emit_pop_r15(&buf) && sqjit_native_emit_pop_r14(&buf) &&
        sqjit_native_emit_pop_rbx(&buf) && sqjit_native_emit_pop_r13(&buf) &&
        sqjit_native_emit_pop_r12(&buf) && sqjit_native_emit_pop_abi_preserved_arg_regs(&buf) &&
        sqjit_native_emit_pop_rbp(&buf) && sqjit_native_emit_ret(&buf);
}
} // namespace
