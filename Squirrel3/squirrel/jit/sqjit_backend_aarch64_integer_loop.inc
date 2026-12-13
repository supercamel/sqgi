// Leaf loops can keep every value in a caller-saved register, including across
// nested backedges. X0 and X1 retain the frame and resume-IP pointers. No VM
// state is published until the last possible guard, so even a late miss can
// resume at the original comparison without replaying an observable effect.
static bool sqjit_a64_integer_loop(SQFunctionProto *proto, SQObjectPtr *stack,
    SQInteger start, SQInteger header, SQInteger end, SQInteger exit, SQJitA64Buffer &buf)
{
    const auto *ins = proto->_instructions;
    if(exit != end + 1 || exit >= proto->_ninstructions || ins[header].op != _OP_JCMP ||
        ins[end].op != _OP_JMP || sizeof(SQObjectPtr) != 16) return false;
    SQSlotSet arrays, integers, written;
    for(SQInteger ip = start; ip <= end; ++ip) {
        const auto &i = ins[ip];
        auto f = sq_bytecode_facts(i, ip, proto->_stacksize);
        if(!f.valid || (f.target >= 0 && (f.target < start || f.target > exit))) return false;
        switch(i.op) {
            case _OP_LINE: case _OP_LOADINT: case _OP_MOVE:
            case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD:
            case _OP_BITW: case _OP_BWNOT: case _OP_INCL:
            case _OP_JCMP: case _OP_JMP: case _OP_JZ: break;
            case _OP_LOAD:
                if(i._arg1 < 0 || i._arg1 >= proto->_nliterals ||
                    sq_type(proto->_literals[i._arg1]) != OT_INTEGER) return false;
                break;
            case _OP_PINCL:
                if(i._arg0 >= proto->_stacksize) return false;
                break;
            case _OP_GET:
                if(i._arg1 == i._arg2) return false;
                arrays.set(i._arg1);
                f.reads.reset(i._arg1);
                break;
            default: return false;
        }
        integers |= f.reads | f.writes;
        written |= f.writes;
    }
    if((arrays & integers).any()) return false;
    SQBytecodeAnalysis analysis;
    if(!analysis.Build(ins, proto->_ninstructions, proto->_stacksize) ||
        analysis.facts[header].target != exit || analysis.facts[end].target != start) return false;
    const auto &live = analysis.live_in[header];

    // X9-X11 are scratch, X16 holds the integer tag, X17 records conditional
    // assignments. Do not touch the platform register X18 or callee saves.
    const unsigned available[] = {2,3,4,5,6,7,8,12,13,14,15};
    unsigned regs[MAX_FUNC_STACKSIZE + 1] = {}, used = 0;
    SQInteger fail;
    if(!sqjit_a64_emit_b_placeholder(&buf, &fail) ||
        !sqjit_a64_emit_mov_imm_x(&buf, 0, SQ_JIT_NATIVE_GUARD_FAILED) ||
        !sqjit_a64_emit_u32(&buf, 0xd65f03c0u) ||
        !sqjit_a64_patch_branch(&buf, fail, buf.size, false, 0)) return false;
    const SQInteger guard_exit = fail + 4;
    auto miss = [&](unsigned cond) {
        SQInteger at;
        return sqjit_a64_emit_bcond_placeholder(&buf, cond, &at) &&
            sqjit_a64_patch_branch(&buf, at, guard_exit, true, cond);
    };
    if(!sqjit_a64_emit_mov_imm_w(&buf, 16, OT_INTEGER) ||
        !sqjit_a64_emit_mov_imm_x(&buf, 17, 0)) return false;
    for(SQInteger slot = 0; slot < proto->_stacksize; ++slot) {
        if(!integers.test(slot) && !arrays.test(slot)) continue;
        if(used >= sizeof(available) / sizeof(*available)) return false;
        regs[slot] = available[used++];
        if(!sqjit_a64_emit_ldr_w(&buf, 9, 0, sqjit_a64_stack_type_disp(slot))) return false;
        if(live.test(slot)) {
            const bool array = arrays.test(slot);
            if(sq_type(stack[slot]) != (array ? OT_ARRAY : OT_INTEGER) ||
                (array && !sqjit_a64_emit_mov_imm_w(&buf, 10, OT_ARRAY)) ||
                !sqjit_a64_emit_cmp_reg(&buf, 9, array ? 10 : 16) || !miss(SQ_JIT_A64_NE) ||
                !sqjit_a64_emit_ldr_x(&buf, regs[slot], 0, sqjit_a64_stack_value_disp(slot))) return false;
        } else {
            // Never overwrite a reference that could require a release hook.
            SQInteger at;
            if(arrays.test(slot) || ISREFCOUNTED(sq_type(stack[slot])) ||
                !sqjit_a64_emit_test_branch(&buf, 9, SQ_JIT_A64_REF_COUNTED_BIT, true, &at) ||
                !sqjit_a64_patch_test_branch(&buf, at, guard_exit)) return false;
        }
    }

    SQInteger offsets[SQ_JIT_A64_IP_TABLE_SIZE], count = 0;
    SQJitA64Reloc branches[SQ_JIT_A64_MAX_RELOCS];
    auto branch = [&](SQInteger target, bool conditional, unsigned cond) {
        SQInteger at;
        return (conditional ? sqjit_a64_emit_bcond_placeholder(&buf, cond, &at) :
                              sqjit_a64_emit_b_placeholder(&buf, &at)) &&
            sqjit_a64_record_reloc(branches, &count, SQ_JIT_A64_MAX_RELOCS, at, target, conditional, cond);
    };
    // The VM has already evaluated the prefix once. Only backedges run it.
    if(start != header && !branch(header, false, 0)) return false;
    for(SQInteger ip = start; ip <= end; ++ip) {
        const auto &i = ins[ip];
        const auto &f = analysis.facts[ip];
        offsets[ip] = buf.size;
        const unsigned dst = regs[i._arg0], left = regs[i._arg2];
        const unsigned right = i._arg1 >= 0 && i._arg1 < proto->_stacksize ? regs[i._arg1] : 0;
        unsigned cond;
        switch(i.op) {
            case _OP_LINE: break;
            case _OP_JCMP:
                if(!sqjit_a64_cmp_false_cond((CmpOP)i._arg3, &cond) ||
                    !sqjit_a64_emit_cmp_reg(&buf, left, dst) || !branch(f.target, true, cond)) return false;
                break;
            case _OP_JZ:
                if(!sqjit_a64_emit_cmp_imm(&buf, dst, 0) || !branch(f.target, true, SQ_JIT_A64_EQ)) return false;
                break;
            case _OP_JMP:
                if(!branch(f.target, false, 0)) return false;
                break;
            case _OP_LOADINT: case _OP_LOAD:
                if(!sqjit_a64_emit_mov_imm_x(&buf, dst, i.op == _OP_LOADINT ?
                    sqjit_loadint_value(i) : _integer(proto->_literals[i._arg1]))) return false;
                break;
            case _OP_MOVE:
                if(!sqjit_a64_emit_mov_reg(&buf, dst, right)) return false;
                break;
            case _OP_ADD:
                if(!sqjit_a64_emit_add_reg(&buf, dst, left, right)) return false;
                break;
            case _OP_SUB:
                if(!sqjit_a64_emit_sub_reg(&buf, dst, left, right)) return false;
                break;
            case _OP_MUL:
                if(!sqjit_a64_emit_mul_reg(&buf, dst, left, right)) return false;
                break;
            case _OP_DIV: case _OP_MOD:
                // A dominating literal in the same basic block also lets the
                // register path use the signed reciprocal sequence.
                if(ip > start && ip != header && !analysis.leaders[ip] &&
                    ins[ip-1].op == _OP_LOADINT && ins[ip-1]._arg0 == i._arg1 &&
                    sqjit_loadint_value(ins[ip-1]) > 0) {
                    if(!sqjit_a64_emit_mov_reg(&buf, 9, left) ||
                        !sqjit_a64_emit_divmod_constant(&buf, sqjit_loadint_value(ins[ip-1]), i.op == _OP_MOD) ||
                        !sqjit_a64_emit_mov_reg(&buf, dst, 9)) return false;
                    break;
                }
                // Leave division by zero and the signed overflow pair to the VM.
                if(!sqjit_a64_emit_cmp_imm(&buf, right, 0) || !miss(SQ_JIT_A64_EQ) ||
                    !sqjit_a64_emit_add_imm(&buf, 9, right, 1) ||
                    !sqjit_a64_emit_cmp_imm(&buf, 9, 0) || !miss(SQ_JIT_A64_EQ) ||
                    !sqjit_a64_emit_sdiv_reg(&buf, i.op == _OP_DIV ? dst : 9, left, right) ||
                    (i.op == _OP_MOD && !sqjit_a64_emit_msub_reg(&buf, dst, 9, right, left))) return false;
                break;
            case _OP_BITW:
                if(!sqjit_a64_emit_bitwise_reg(&buf, i._arg3, dst, left, right)) return false;
                break;
            case _OP_BWNOT:
                if(!sqjit_a64_emit_u32(&buf, 0xaa2003e0u | (right << 16) | dst)) return false;
                break;
            case _OP_INCL: case _OP_PINCL:
                if(i.op == _OP_PINCL && !sqjit_a64_emit_mov_reg(&buf, dst, right)) return false;
                if(i._arg3 == 1) {
                    if(!sqjit_a64_emit_add_imm(&buf, right, right, 1)) return false;
                } else if(i._arg3 != 255 || !sqjit_a64_emit_sub_imm(&buf, right, right, 1)) return false;
                break;
            case _OP_GET:
                // Unsigned comparison rejects negative indices too. No calls
                // or stores can change the array between the check and load.
                if(!sqjit_a64_emit_ldr_x(&buf, 9, right, SQArray::RawSizeOffset()) ||
                    !sqjit_a64_emit_cmp_reg(&buf, left, 9) || !miss(SQ_JIT_A64_HS) ||
                    !sqjit_a64_emit_ldr_x(&buf, 9, right, SQArray::RawValuesOffset()) ||
                    !sqjit_a64_emit_add_reg_lsl(&buf, 9, 9, left, 4) ||
                    !sqjit_a64_emit_ldr_w(&buf, 10, 9, offsetof(SQObject, _type)) ||
                    !sqjit_a64_emit_cmp_reg(&buf, 10, 16) || !miss(SQ_JIT_A64_NE) ||
                    !sqjit_a64_emit_ldr_x(&buf, dst, 9, offsetof(SQObject, _unVal))) return false;
                break;
            default: return false;
        }
        // ORR X17, X17, #bit. A skipped block must leave even dead VM slots
        // unchanged, since later bytecode can reuse them with another tag.
        for(SQInteger slot = 0; slot < proto->_stacksize; ++slot)
            if(f.writes.test(slot) && !live.test(slot) &&
                !sqjit_a64_emit_u32(&buf, 0xb2400231u | ((64u - regs[slot]) << 16))) return false;
    }
    offsets[exit] = buf.size;
    for(SQInteger n = 0; n < count; ++n) {
        const auto &b = branches[n];
        if(!sqjit_a64_patch_branch(&buf, b.patch_offset, offsets[b.target_ip], b.conditional, b.cond)) return false;
    }
    for(SQInteger slot = 0; slot < proto->_stacksize; ++slot) {
        if(!written.test(slot)) continue;
        SQInteger skip;
        if(!live.test(slot) && (!sqjit_a64_emit_test_branch(&buf, 17, regs[slot], false, &skip) ||
            !sqjit_a64_emit_str_w(&buf, 16, 0, sqjit_a64_stack_type_disp(slot)))) return false;
        if(!sqjit_a64_emit_str_x(&buf, regs[slot], 0, sqjit_a64_stack_value_disp(slot)) ||
            (!live.test(slot) && !sqjit_a64_patch_test_branch(&buf, skip, buf.size))) return false;
    }
    return sqjit_a64_emit_mov_imm_x(&buf, 9, exit) && sqjit_a64_emit_str_x(&buf, 9, 1, 0) &&
        sqjit_a64_emit_mov_imm_x(&buf, 0, SQ_JIT_NATIVE_RETURNED) && sqjit_a64_emit_u32(&buf, 0xd65f03c0u);
}
