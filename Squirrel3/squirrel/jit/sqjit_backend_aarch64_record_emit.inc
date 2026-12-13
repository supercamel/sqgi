// Included inside RecordLoop. Keep X0 as the base of the cell buffer.
// X9-X12 are scratch. All other registers used here are caller-saved.
    bool emit(const std::vector<int> &last, bool) {
        SQJitA64Buffer buf = {};
        std::vector<signed char> regs;
        allocateRegisters(last, {1,2,3,4,5,6,7,8,13,14,15,16,17}, regs);
        const int count = (int)nodes.size();
        auto offset = [count](int id) { return (count - 1 - id) * 8; };
        if(!sqjit_a64_emit_mov_imm_x(&buf, 9, count * 8) ||
           !sqjit_a64_emit_sub_reg(&buf, 0, 0, 9)) return false;
        for(int n = 0; n < count; ++n)
            if(nodes[n].op == Input && regs[n] >= 0 &&
               !sqjit_a64_emit_ldr_x(&buf, regs[n], 0, offset(n))) return false;
        auto load = [&](int id, int tmp) {
            if(regs[id] >= 0) return (int)regs[id];
            if(nodes[id].op == Constant)
                return sqjit_a64_emit_mov_imm_x(&buf, tmp, nodes[id].arg) ? tmp : -1;
            return sqjit_a64_emit_ldr_x(&buf, tmp, 0, offset(id)) ? tmp : -1;
        };
        auto store = [&](int id, int src) {
            if(regs[id] < 0) return sqjit_a64_emit_str_x(&buf, src, 0, offset(id));
            return regs[id] == src || sqjit_a64_emit_mov_reg(&buf, regs[id], src);
        };
        SQInteger begin = buf.size;
        for(int k = 0; k < count; ++k) {
            const auto &n = nodes[k];
            if(n.op == Constant || n.op == Input || (last[k] < 0 && n.op != Write)) continue;
            int x = load(n.a, 9);
            int y = n.b < 0 ? 0 : load(n.b, 10);
            int out = regs[k] < 0 ? 9 : regs[k];
            if(x < 0 || y < 0) return false;
            switch(n.op) {
            case Read:
                if(!sqjit_a64_emit_ldr_x(&buf, out, x, n.arg)) return false;
                break;
            case Write:
                if(!sqjit_a64_emit_str_x(&buf, y, x, n.arg)) return false;
                continue;
            case Index:
                if(!sqjit_a64_emit_add_reg_lsl(&buf, 11, x, y, 3) ||
                   !sqjit_a64_emit_ldr_x(&buf, out, 11, 0)) return false;
                break;
            case Add: if(!sqjit_a64_emit_add_reg(&buf, out, x, y)) return false; break;
            case Sub: if(!sqjit_a64_emit_sub_reg(&buf, out, x, y)) return false; break;
            case Mul: if(!sqjit_a64_emit_mul_reg(&buf, out, x, y)) return false; break;
            case Bits:
                if(!sqjit_a64_emit_bitwise_reg(&buf, (unsigned)n.arg, out, x, y)) return false;
                break;
            case Remainder:
                if(!sqjit_a64_emit_sdiv_reg(&buf, 11, x, y) ||
                   !sqjit_a64_emit_msub_reg(&buf, out, 11, y, x)) return false;
                break;
            case Select: {
                const auto &t = comparisons[n.arg];
                int a = load(t.lhs, 11), b = load(t.rhs, 12);
                unsigned cc = t.mode == CMP_L ? SQ_JIT_A64_LT : t.mode == CMP_LE ? SQ_JIT_A64_LE :
                              t.mode == CMP_G ? SQ_JIT_A64_GT : SQ_JIT_A64_GE;
                // cmp lhs, rhs / csel out, yes, no, cc
                if(a < 0 || b < 0 || !sqjit_a64_emit_cmp_reg(&buf, a, b) ||
                   !sqjit_a64_emit_u32(&buf, 0x9a800000u | (y << 16) | (cc << 12) | (x << 5) | out)) return false;
                break;
            }
            case DecimalLength: {
                // Derive the magnitude's bit width, then apply the same
                // decimal boundary test as the x86-64 backend.
                if(x != 9 && !sqjit_a64_emit_mov_reg(&buf, 9, x)) return false;
                if(!sqjit_a64_emit_cmp_imm(&buf, 9, 0) ||
                   !sqjit_a64_emit_u32(&buf, 0xda89a52a) || // cneg x10,x9,lt
                   !sqjit_a64_emit_u32(&buf, 0xdac0114b) || // clz x11,x10
                   !sqjit_a64_emit_sub_reg(&buf, 11, 31, 11) ||
                   !sqjit_a64_emit_add_imm(&buf, 11, 11, 64) ||
                   !sqjit_a64_emit_mov_imm_x(&buf, 12, 1233) ||
                   !sqjit_a64_emit_mul_reg(&buf, 11, 11, 12) ||
                   !sqjit_a64_emit_u32(&buf, 0xd34cfd6b) || // lsr x11,x11,#12
                   !sqjit_a64_emit_mov_imm_x(&buf, 12, (SQInteger)(intptr_t)decimalPowers()) ||
                   !sqjit_a64_emit_u32(&buf, 0xf86b798c) || // ldr x12,[x12,x11,lsl #3]
                   !sqjit_a64_emit_cmp_reg(&buf, 10, 12) ||
                   !sqjit_a64_emit_u32(&buf, 0x9a8b356b) || // cinc x11,x11,hs
                   !sqjit_a64_emit_u32(&buf, 0xcb89fd69)) return false; // sub x9,x11,x9,asr #63
                out = 9;
                break;
            }
            default: return false;
            }
            if(!store(k, out)) return false;
        }
        int i = load(counter, 9), limit = load(bound, 10);
        SQInteger done, back;
        if(i < 0 || limit < 0 || !sqjit_a64_emit_cmp_reg(&buf, i, limit) ||
           !sqjit_a64_emit_bcond_placeholder(&buf, SQ_JIT_A64_GE, &done)) return false;
        // Do not replace a postfix result on the exit edge.
        for(auto &pair : carried) {
            int src = load(pair.second, 9);
            if(src < 0 || !store(pair.first, src)) return false;
        }
        for(auto &cycle : cycles) {
            int index = load(cycle.first, 9);
            if(index < 0 || !sqjit_a64_emit_add_imm(&buf, 9, index, 1) ||
               !sqjit_a64_emit_mov_imm_x(&buf, 10, cycle.second) ||
               !sqjit_a64_emit_cmp_reg(&buf, 9, 10) ||
               !sqjit_a64_emit_u32(&buf, 0x9a8903e9) || // csel x9,xzr,x9,eq
               !store(cycle.first, 9)) return false;
        }
        for(auto &s : strides) {
            int idx = load(s.index, 9), step = load(s.step, 10);
            if(idx < 0 || step < 0 || !sqjit_a64_emit_add_reg(&buf, 9, idx, step)) return false;
            int width = load(s.modulus, 10);
            if(width < 0 || (width != 10 && !sqjit_a64_emit_mov_reg(&buf, 10, width)) ||
               !sqjit_a64_emit_u32(&buf, 0xeb0a012b) || // subs x11,x9,x10
               !sqjit_a64_emit_u32(&buf, 0x9a8b3129) || // csel x9,x9,x11,lo
               !store(s.index, 9)) return false;
        }
        if(!sqjit_a64_emit_b_placeholder(&buf, &back) ||
           !sqjit_a64_patch_branch(&buf, back, begin, false, 0) ||
           !sqjit_a64_patch_branch(&buf, done, buf.size, true, SQ_JIT_A64_GE)) return false;
        for(auto &o : outputs) {
            if(!o.v.scalarOrPointer()) continue;
            int id = o.v.id;
            if(regs[id] >= 0 && !sqjit_a64_emit_str_x(&buf, regs[id], 0, offset(id))) return false;
        }
        return sqjit_a64_emit_u32(&buf, 0xd65f03c0u) && body.Install(buf.bytes, buf.size);
    }
