// AAPCS64 trace body. x19..x22 hold cells, object bindings, the VM argument
// window and ExecCtx. No VM-visible store is permitted before the last guard.
// The shared runtime owns publication, including reference count changes.
struct Emitter : TracePlan {
    SQJitA64Buffer buf = {};
    std::vector<std::pair<SQInteger, unsigned>> misses;
    bool ok = true;
    int lastObject = -1, lastTag = -1;

    // D16..D31 are volatile under AAPCS64. SSA cells only need a backing
    // store if still live at eviction, a call or final publication.
    int held[16];
    std::vector<int> uses;
    explicit Emitter(Trace &t) : TracePlan(t)
    {
        buf.enableTraceGrowth();
        for(int &cell : held) cell = -1;
    }
    void spill(int r)
    {
        int &cell = held[r];
        if(cell >= 0 && uses[cell]) ok &= sqjit_a64_emit_str_float(&buf, 16 + r, 19, cell * 8);
        cell = -1;
    }
    void flush()
    {
        for(int r = 0; r < 16; ++r) spill(r);
    }
    int define(int cell)
    {
        int slot = 0;
        for(int r = 0; r < 16; ++r) {
            if(held[r] < 0 || !uses[held[r]]) {
                slot = r;
                break;
            }
            if(uses[held[r]] < uses[held[slot]]) slot = r;
        }
        spill(slot);
        held[slot] = cell;
        return 16 + slot;
    }
    int operand(int cell, int scratch)
    {
        --uses[cell];
        for(int r = 0; r < 16; ++r)
            if(held[r] == cell) return 16 + r;
        ok &= sqjit_a64_emit_ldr_float(&buf, scratch, 19, cell * 8);
        return scratch;
    }
    size_t codeSize() const { return buf.size; }
    void word(uint32_t instruction) { ok &= sqjit_a64_emit_u32(&buf, instruction); }
    void imm(int reg, uint64_t value) { ok &= sqjit_a64_emit_mov_imm_x(&buf, reg, (SQInteger)value); }
    void load(int dst, int base, SQInteger offset) { ok &= sqjit_a64_emit_ldr_x(&buf, dst, base, offset); }
    void cmp(int lhs, int rhs) { ok &= sqjit_a64_emit_cmp_reg(&buf, lhs, rhs); }
    void miss(unsigned cond)
    {
        SQInteger pos;
        if(!sqjit_a64_emit_bcond_placeholder(&buf, cond, &pos)) ok = false;
        else misses.emplace_back(pos, cond);
    }
    void call(uintptr_t fn)
    {
        flush();
        lastObject = lastTag = -1;
        imm(16, fn);
        ok &= sqjit_a64_emit_blr_x16(&buf);
    }
    void object(int id)
    {
        if(lastObject != id) load(13, 20, id * 16 + 8);
        lastObject = id;
    }

    // The receiver was bound by an earlier node. Check the tag before
    // interpreting the payload as a pointer, even for a dead numeric load.
    void input(const Input &in, int base, SQInteger offset, bool used)
    {
        const auto &v = in.value;
        const int tag = (int)sq_type(v.sample);
        ok &= sqjit_a64_emit_ldr_w(&buf, 9, base, offset);
        if(lastTag != tag) ok &= sqjit_a64_emit_mov_imm_w(&buf, 14, tag);
        lastTag = tag;
        cmp(9, 14);
        miss(SQ_JIT_A64_NE);
        if(v.cell >= 0) {
            if(used && tag == OT_FLOAT)
                ok &= sqjit_a64_emit_ldr_float(&buf, define(v.cell), base, offset + 8);
            else if(used) {
                load(9, base, offset + 8);
                ok &= sqjit_a64_emit_str_x(&buf, 9, 19, v.cell * 8);
            }
            return;
        }
        load(13, base, offset + 8);
        lastObject = v.object;
        if(v.object < 0) {
            imm(10, _rawval(v.sample));
            cmp(13, 10);
            miss(SQ_JIT_A64_NE);
            return;
        }
        const SQInteger slot = v.object * 16;
        if(in.alias) {
            load(10, 20, slot + 8);
            cmp(13, 10);
            miss(SQ_JIT_A64_NE);
        }
        if(trace.shapes[v.object]) {
            load(9, 13, offsetof(SQInstance, _class));
            imm(10, (uintptr_t)trace.shapes[v.object]);
            cmp(9, 10);
            miss(SQ_JIT_A64_NE);
        } else if(trace.protos[v.object]) {
            load(9, 13, offsetof(SQClosure, _function));
            imm(10, (uintptr_t)trace.protos[v.object]);
            cmp(9, 10);
            miss(SQ_JIT_A64_NE);
            load(9, 13, offsetof(SQClosure, _env));
            cmp(9, 31);
            miss(SQ_JIT_A64_NE);
        } else if(tag == OT_OUTER) {
            load(9, 13, offsetof(SQOuter, _valptr));
            ok &= sqjit_a64_emit_add_imm(&buf, 10, 13, offsetof(SQOuter, _value));
            cmp(9, 10);
            miss(SQ_JIT_A64_NE);
        }
        ok &= sqjit_a64_emit_str_w(&buf, 14, 20, slot);
        ok &= sqjit_a64_emit_str_x(&buf, 13, 20, slot + 8);
    }

    void integerOp(const Node &n)
    {
        load(9, 19, n.a * 8);
        if(n.b >= 0) load(10, 19, n.b * 8);
        switch(n.op) {
        case IOP_ADD: ok &= sqjit_a64_emit_add_reg(&buf, 9, 9, 10); break;
        case IOP_SUB: ok &= sqjit_a64_emit_sub_reg(&buf, 9, 9, 10); break;
        case IOP_MUL: ok &= sqjit_a64_emit_mul_reg(&buf, 9, 9, 10); break;
        case IOP_DIV: case IOP_MOD:
            cmp(10, 31);
            miss(SQ_JIT_A64_EQ);
            // Only MIN / -1 needs the VM's overflow and remainder rules.
            imm(11, uint64_t(1) << 63);
            word(0xb100055fu); // cmn x10,#1
            word(0xfa4b0120u); // ccmp x9,x11,#0,eq
            miss(SQ_JIT_A64_EQ);
            ok &= sqjit_a64_emit_sdiv_reg(&buf, n.op == IOP_DIV ? 9 : 11, 9, 10);
            if(n.op == IOP_MOD) ok &= sqjit_a64_emit_msub_reg(&buf, 9, 11, 10, 9);
            break;
        case IOP_AND: case IOP_OR: case IOP_XOR: case IOP_SHL: case IOP_SHR: case IOP_USHR: {
            static const unsigned ops[] = {BW_AND, BW_OR, BW_XOR, BW_SHIFTL, BW_SHIFTR, BW_USHIFTR};
            ok &= sqjit_a64_emit_bitwise_reg(&buf, ops[n.op - IOP_AND], 9, 9, 10);
            break;
        }
        case IOP_NEG: ok &= sqjit_a64_emit_sub_reg(&buf, 9, 31, 9); break;
        case IOP_BWNOT: word(0xaa2903e9u); break; // mvn x9,x9
        case IOP_ABS:
            cmp(9, 31);
            word(0xda895529u); // cneg x9,x9,mi
            break;
        case IOP_MIN: case IOP_MAX:
            cmp(9, 10);
            word(0x9a8a0129u | ((n.op == IOP_MIN ? SQ_JIT_A64_LT : SQ_JIT_A64_GT) << 12));
            break;
        default: ok = false; return;
        }
        ok &= sqjit_a64_emit_str_x(&buf, 9, 19, n.out * 8);
    }

    void integerGuard(const Node &n)
    {
        load(9, 19, n.a * 8);
        if(n.kind == ITruthGuard) {
            cmp(9, 31);
            miss(n.expected ? SQ_JIT_A64_EQ : SQ_JIT_A64_NE);
            return;
        }
        load(10, 19, n.b * 8);
        cmp(9, 10);
        if(n.kind == IEqConst) {
            miss(SQ_JIT_A64_NE);
            return;
        }
        unsigned match;
        switch(n.op) {
        case Equal: match = SQ_JIT_A64_EQ; break;
        case CMP_L: match = SQ_JIT_A64_LT; break;
        case CMP_LE: match = SQ_JIT_A64_LE; break;
        case CMP_G: match = SQ_JIT_A64_GT; break;
        case CMP_GE: match = SQ_JIT_A64_GE; break;
        case CMP_3W:
            match = n.expected < 0 ? SQ_JIT_A64_LT : n.expected > 0 ? SQ_JIT_A64_GT : SQ_JIT_A64_EQ;
            miss(match ^ 1);
            return;
        default: ok = false; return;
        }
        miss(n.expected ? match ^ 1 : match);
    }

    void floatingOp(const Node &n)
    {
        if(n.kind == I2F) {
            load(9, 19, n.a * 8);
            ok &= sqjit_a64_emit_scvtf_float_x(&buf, define(n.out), 9);
            return;
        }
        if(n.kind == FCmpGuard || n.kind == FCall) {
            // Helpers use the standard D0..D2 argument registers. Save live
            // values first, including any arguments held in the cache.
            flush();
            operand(n.a, 0);
            if(n.b >= 0) operand(n.b, 1);
            if(n.c >= 0) operand(n.c, 2);
            if(n.kind == FCmpGuard) {
                call((uintptr_t)comparison((int)n.op));
                ok &= sqjit_a64_emit_mov_imm_w(&buf, 9, (uint32_t)n.expected);
                word(0x6b09001fu); // cmp w0,w9 (three-way can return -1)
                miss(SQ_JIT_A64_NE);
            } else {
                call(n.op);
                ok &= sqjit_a64_emit_str_float(&buf, 0, 19, n.out * 8);
            }
            return;
        }
        // Read both operands before reusing a register at its last use.
        const int a = operand(n.a, 0);
        const int b = n.b < 0 ? -1 : operand(n.b, 1);
        const int dest = define(n.out);
        if(n.kind == FArith) ok &= sqjit_a64_emit_fop_float(&buf, (SQOpcode)n.op, dest, a, b);
        else if(n.op == (uintptr_t)negate) ok &= sqjit_a64_emit_fneg_float(&buf, dest, a);
        else if(n.op == (uintptr_t)sq_native_math_spec(SQ_NATIVE_MATH_SQRT)->unary)
            word(0x1e61c000u | (a << 5) | dest); // fsqrt
        else word(0x1e60c000u | (a << 5) | dest); // fabs
    }

    void lower()
    {
        word(0xa9bd7bfdu); // stp x29,x30,[sp,#-48]!
        word(0x910003fdu); // mov x29,sp
        word(0xa90153f3u); // stp x19,x20,[sp,#16]
        word(0xa9025bf5u); // stp x21,x22,[sp,#32]
        for(int k = 0; k < 4; ++k) ok &= sqjit_a64_emit_mov_reg(&buf, 19 + k, k);
        uses = useCounts();
        for(const auto &n : nodes) {
            if(!ok) return;
            const bool used = n.out >= 0 && uses[n.out];
            if(isPure(n.kind) && !used) continue;
            switch(n.kind) {
            case LoadStack: case LoadField: case LoadElemConst: case LoadElemDyn:
            case LoadOuterObj: case LoadOuterVal: case CheckLength: {
                const auto &in = trace.inputs[n.op];
                if(n.kind == LoadStack) {
                    input(in, 21, in.index * 16, used);
                    break;
                }
                if(in.base >= 0) object(in.base);
                else {
                    if(n.kind != LoadOuterObj) { ok = false; return; }
                    imm(13, (uintptr_t)in.closure);
                    lastObject = -1;
                }
                if(n.kind == LoadField)
                    input(in, 13, offsetof(SQInstance, _values) + in.index * 16, used);
                else if(n.kind == LoadOuterVal)
                    input(in, 13, offsetof(SQOuter, _value), used);
                else if(n.kind == LoadOuterObj) {
                    load(11, 13, offsetof(SQClosure, _outervalues));
                    input(in, 11, in.index * 16, used);
                } else {
                    load(10, 13, SQArray::RawSizeOffset());
                    if(n.kind == CheckLength) {
                        imm(9, _integer(in.value.sample));
                        cmp(9, 10);
                        miss(SQ_JIT_A64_NE);
                        break;
                    }
                    if(n.kind == LoadElemDyn) load(9, 19, n.b * 8);
                    else imm(9, in.index);
                    cmp(9, 10);
                    miss(SQ_JIT_A64_HS); // Reject negative indices as well.
                    load(11, 13, SQArray::RawValuesOffset());
                    ok &= sqjit_a64_emit_add_reg_lsl(&buf, 11, 11, 9, 4);
                    input(in, 11, 0, used);
                }
                break;
            }
            case CheckDistinct:
                object(n.a);
                load(9, 20, n.b * 16 + 8);
                cmp(13, 9);
                miss(SQ_JIT_A64_EQ);
                break;
            case CppInput:
                ok &= sqjit_a64_emit_mov_reg(&buf, 0, 22);
                imm(1, n.op);
                call((uintptr_t)traceCppInput);
                word(0x7100001fu); // cmp w0,#0
                miss(SQ_JIT_A64_EQ);
                break;
            case IArith: case IUnary: case IDivMod: integerOp(n); break;
            case ICmpGuard: case ITruthGuard: case IEqConst: integerGuard(n); break;
            case I2F: case FArith: case FUnary: case FCall: case FCmpGuard: floatingOp(n); break;
            }
        }
        flush();
    }

    bool finish()
    {
        if(!ok) return false;
        imm(0, 1);
        word(0x14000002u); // b epilogue
        for(const auto &m : misses)
            if(!sqjit_a64_patch_branch(&buf, m.first, buf.size, true, m.second)) return false;
        word(0x52800000u); // mov w0,#0
        word(0xa9425bf5u); // ldp x21,x22,[sp,#32]
        word(0xa94153f3u); // ldp x19,x20,[sp,#16]
        word(0xa8c37bfdu); // ldp x29,x30,[sp],#48
        word(0xd65f03c0u); // ret
        return ok;
    }

    bool install(SQJitCode &code)
    {
        if(finish()) return code.Install(buf.data(), buf.size);
        auto *p = trace.entry->_function;
        if(buf.size == SQJitA64Buffer::TraceLimit && sqjit_context(p->_sharedstate).trace)
            scprintf(_SC("[sqjit] trace code limit %s/%d bytes=%d\n"), sqjit_diag_proto_name(p),
                     (int)p->_ninstructions, (int)buf.size);
        return false;
    }
};

// Large scalar batches use two separate leaf routines. Check all old tags
// before the runtime permits publication, including slots overwritten without
// a preceding read. x0 points at the cells, x9 at the fixed bindings array.
struct Fields {
    SQJitA64Buffer buf = {};
    int owner = -1;
    bool ok;
    explicit Fields(Trace &trace)
        : ok(sqjit_a64_emit_mov_imm_x(&buf, 9, (SQInteger)(uintptr_t)trace.refs.data())) {}

    SQInteger address(int base, int index, bool isOuter)
    {
        if(owner != base) {
            ok &= sqjit_a64_emit_ldr_x(&buf, 10, 9, base * sizeof(SQObject) + offsetof(SQObject, _unVal));
            owner = base;
        }
        return isOuter ? offsetof(SQOuter, _value)
                       : offsetof(SQInstance, _values) + index * sizeof(SQObjectPtr);
    }
    void check(const Trace &trace)
    {
        ok &= sqjit_a64_emit_mov_imm_w(&buf, 11, 0);
        for(const auto &s : trace.plain) {
            if(s.provenScalar) continue;
            auto offset = address(s.base, s.index, s.isOuter);
            ok &= sqjit_a64_emit_ldr_w(&buf, 12, 10, offset);
            ok &= sqjit_a64_emit_bitwise_reg(&buf, BW_OR, 11, 11, 12);
        }
        ok &= sqjit_a64_emit_mov_imm_w(&buf, 12, SQOBJECT_REF_COUNTED);
        ok &= sqjit_a64_emit_and_reg(&buf, 11, 11, 12);
        ok &= sqjit_a64_emit_cmp_imm(&buf, 11, 0);
        ok &= sqjit_a64_emit_cset(&buf, 0, SQ_JIT_A64_EQ);
    }
    void write(const Trace &trace)
    {
        int tag = -1;
        for(const auto &s : trace.plain) {
            auto offset = address(s.base, s.index, s.isOuter);
            if(tag != (int)sq_type(s.value)) {
                tag = (int)sq_type(s.value);
                ok &= sqjit_a64_emit_mov_imm_w(&buf, 11, tag);
            }
            if(s.cell >= 0) ok &= sqjit_a64_emit_ldr_x(&buf, 12, 0, s.cell * 8);
            else ok &= sqjit_a64_emit_mov_imm_x(&buf, 12, (SQInteger)_rawval(s.value));
            ok &= sqjit_a64_emit_str_w(&buf, 11, 10, offset);
            ok &= sqjit_a64_emit_str_x(&buf, 12, 10, offset + offsetof(SQObject, _unVal));
        }
        ok &= sqjit_a64_emit_mov_imm_w(&buf, 0, 1);
    }
    bool install(SQJitCode &code)
    {
        return ok && sqjit_a64_emit_u32(&buf, 0xd65f03c0u) && code.Install(buf.bytes, buf.size);
    }
};
