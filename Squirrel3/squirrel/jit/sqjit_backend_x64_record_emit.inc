// Included inside RecordLoop.
    static bool decimalLength(SQJitNativeCodeBuffer *b) {
        static const unsigned char code[] = {
            0x48,0x99, 0x48,0x31,0xd0, 0x48,0x29,0xd0, // cqo, xor rax,rdx, sub rax,rdx
            0x48,0x89,0xc1, 0x48,0x83,0xc9,0x01,       // rcx = magnitude | 1
            0x48,0x0f,0xbd,0xc9, 0xff,0xc1,            // bsr rcx,rcx, inc ecx
            0x69,0xc9,0xd1,0x04,0,0, 0xc1,0xe9,0x0c,  // ecx = width * 1233 >> 12
            0x49,0x3b,0x04,0xc8, 0x48,0x83,0xd9,0xff, // add one if magnitude >= powers[rcx]
            0x48,0x29,0xd1, 0x48,0x89,0xc8             // add sign length, return in rax
        };
        if(!sqjit_native_emit_mov_r8_i64(b,(SQInteger)(intptr_t)decimalPowers())) return false;
        for(auto byte : code) if(!sqjit_native_emit_u8(b,byte)) return false;
        return true;
    }

    // The shared scalar emitter addresses cells downwards from RBP. This
    // leaf makes no calls, so every register except RAX/RCX and the frame
    // pointers can hold a value. Keep entry bindings live over the backedge.
    bool emit(const std::vector<int> &last, bool clobbersRdxR8) {
        SQJitNativeCodeBuffer buf;
        auto *b = &buf;
        int count = (int)nodes.size();
        if(clobbersRdxR8) allocateRegisters(last, {9,10,11,6,7,3,12,13,14,15}, buf.integer_registers);
        else allocateRegisters(last, {8,9,10,11,2,6,7,3,12,13,14,15}, buf.integer_registers);
        auto byte = [&](unsigned char x) { return sqjit_native_emit_u8(b, x); };
        if(!sqjit_native_emit_push_rbp(b) || !sqjit_native_emit_push_abi_preserved_arg_regs(b) ||
           !sqjit_native_emit_push_rbx(b) || !sqjit_native_emit_push_r12(b) || !sqjit_native_emit_push_r13(b) ||
           !sqjit_native_emit_push_r14(b) || !sqjit_native_emit_push_r15(b) ||
           !byte(0x48) || !byte(0x89) || !byte(SQJIT_ABI_WIN64 ? 0xcd : 0xfd)) return false;
        for(int n = 0; n < count; ++n)
            if(nodes[n].op == Input && !sqjit_native_sync_pinned_slot_from_local(b, n)) return false;
        SQInteger begin = buf.size;
        int inRax = -1;
        auto load = [&](int id) {
            if(inRax == id) return true;
            inRax = id;
            return nodes[id].op == Constant ? sqjit_native_emit_mov_rax_imm64(b, nodes[id].arg)
                                            : sqjit_native_emit_mov_rax_mem(b, id);
        };
        for(int k = 0; k < count; ++k) {
            auto n = nodes[k];
            if(n.op == Constant || n.op == Input || (last[k] < 0 && n.op != Write)) continue;
            if(n.op == Select) {
                const auto &t = comparisons[n.arg];
                unsigned cc = t.mode == CMP_L ? SQ_JIT_JCC_L : t.mode == CMP_LE ? SQ_JIT_JCC_LE :
                              t.mode == CMP_G ? SQ_JIT_JCC_G : SQ_JIT_JCC_GE;
                // The MOV loads preserve the signed comparison flags.
                // CMOVcc uses the same condition nibble as Jcc.
                if(!load(t.lhs) || !sqjit_native_emit_cmp_rax_mem(b, t.rhs) || !load(n.b) ||
                   !sqjit_native_emit_mov_rcx_mem(b, n.a) || !byte(0x48) || !byte(0x0f) ||
                   !byte(0x40 | (cc & 15)) || !byte(0xc1) || !sqjit_native_emit_mov_mem_rax(b, k)) return false;
                inRax = k;
                continue;
            }
            if(!load(n.a)) return false;
            bool imm = n.b >= 0 && nodes[n.b].op == Constant;
            SQInteger value = imm ? nodes[n.b].arg : 0;
            bool small = imm && sqjit_native_is_int32(value);
            switch(n.op) {
            case Read: // mov rax,[rax + field]
                if(!byte(0x48) || !byte(0x8b) || !byte(0x80) || !sqjit_native_emit_i32(b, n.arg)) return false;
                break;
            case Write: // mov [rax + field],rcx
                if(!sqjit_native_emit_mov_rcx_mem(b,n.b) || !byte(0x48) || !byte(0x89) || !byte(0x88) ||
                   !sqjit_native_emit_i32(b,n.arg)) return false;
                continue;
            case Index: // mov rax,[rax + rcx*8]
                if(!sqjit_native_emit_mov_rcx_mem(b,n.b) || !byte(0x48) || !byte(0x8b) ||
                   !byte(0x04) || !byte(0xc8)) return false;
                break;
            case Add:
                if(!(small ? sqjit_native_emit_add_rax_i32(b,value) : sqjit_native_emit_add_rax_mem(b,n.b)))
                    return false;
                break;
            case Sub:
                if(!(small ? sqjit_native_emit_sub_rax_i32(b,value) : sqjit_native_emit_sub_rax_mem(b,n.b)))
                    return false;
                break;
            case Mul:
                if(!(small ? sqjit_native_emit_imul_rax_i32(b,value) : sqjit_native_emit_imul_rax_mem(b,n.b)))
                    return false;
                break;
            case Bits:
                if(!sqjit_native_emit_bitwise_rax(b, (unsigned char)n.arg, n.b, imm ? &value : nullptr))
                    return false;
                break;
            case Remainder:
                if(!sqjit_native_emit_divmod_constant(b,value,true)) return false;
                break;
            case DecimalLength:
                if(!decimalLength(b)) return false;
                break;
            default: return false;
            }
            if(!sqjit_native_emit_mov_mem_rax(b,k)) return false;
            inRax = k;
        }
        // Exit before replacing any old induction values. A postfix result
        // in a caller slot must see the penultimate counter on loop exit.
        SQInteger done, back;
        if(!load(counter) || !sqjit_native_emit_cmp_rax_mem(b,bound) ||
           !sqjit_native_emit_jcc_placeholder(b,SQ_JIT_JCC_GE,&done)) return false;
        for(auto &pair : carried)
            if(!load(pair.second) || !sqjit_native_emit_mov_mem_rax(b,pair.first)) return false;
        for(auto &cycle : cycles) {
            if(!load(cycle.first) || !byte(0x31) || !byte(0xc9) || // xor ecx,ecx
               !sqjit_native_emit_add_rax_i32(b,1) || !sqjit_native_emit_cmp_rax_i32(b,cycle.second) ||
               !byte(0x48) || !byte(0x0f) || !byte(0x44) || !byte(0xc1) || // cmove rax,rcx
               !sqjit_native_emit_mov_mem_rax(b,cycle.first)) return false;
            inRax = -1;
        }
        for(auto &s : strides) {
            // Both operands are below the guarded width. Subtract it
            // once and select the unreduced sum if there was a borrow.
            if(!load(s.index) || !sqjit_native_emit_add_rax_mem(b,s.step) ||
               !byte(0x48) || !byte(0x89) || !byte(0xc1) || // mov rcx,rax
               !sqjit_native_emit_sub_rax_mem(b,s.modulus) ||
               !byte(0x48) || !byte(0x0f) || !byte(0x42) || !byte(0xc1) || // cmovb rax,rcx
               !sqjit_native_emit_mov_mem_rax(b,s.index)) return false;
            inRax = -1;
        }
        if(!sqjit_native_emit_jmp_placeholder(b,&back) || !sqjit_native_patch_i32(b,back,begin-back-4) ||
           !sqjit_native_patch_i32(b,done,buf.size-done-4)) return false;
        inRax = counter; // The taken exit edge bypasses the backedge moves.
        for(auto &o : outputs) {
            if(!o.v.scalarOrPointer()) continue;
            int id = o.v.id;
            if(buf.integer_registers[id] >= 0 && (!load(id) || !sqjit_native_emit_mov_local_mem_rax(b,id)))
                return false;
        }
        if(!sqjit_native_emit_pop_r15(b) || !sqjit_native_emit_pop_r14(b) || !sqjit_native_emit_pop_r13(b) ||
           !sqjit_native_emit_pop_r12(b) || !sqjit_native_emit_pop_rbx(b) ||
           !sqjit_native_emit_pop_abi_preserved_arg_regs(b) || !sqjit_native_emit_pop_rbp(b) ||
           !sqjit_native_emit_ret(b)) return false;
        return body.Install(buf.Bytes(), buf.size);
    }
