// prepare() checks every key and value, and excludes delegates and epoch
// guards. No slot address may survive a call that can rehash the table.
static SQInstance *gl_table_lookup_int(SQTable *table, SQInteger key)
{
    SQObjectPtr *slot = table->GetRawSlot(SQObjectPtr(key));
    return slot ? _instance(*slot) : nullptr;
}

static SQInstance *gl_table_replace_int(SQTable *table, SQInteger key, SQInstance *value)
{
    SQObjectPtr k(key);
    if(SQObjectPtr *slot = table->GetRawSlot(k)) {
        SQInstance *old = _instance(*slot);
        __ObjAddRef(value);
        _instance(*slot) = value; // Transfer the old reference to the caller.
        return old;
    }
    table->NewSlot(k, SQObjectPtr(value));
    return nullptr;
}

static void gl_release_edges(SQInteger *first, SQInteger *last)
{
    while(first != last) {
        auto *inst = reinterpret_cast<SQInstance *>(*first++);
        __ObjRelease(inst);
    }
}

// The shared plan guards the type and identity of each method and field.
// Plain instances may exchange links without changing the owners until
// publishLinks(). A failed receiver or index check can replay a trip only
// before its first store.
bool GraphLoop::lower()
{
    if(sizeof(SQObjectPtr) != 16 || sizeof(SQFloat) != 8) return false;
    SQJitA64Buffer buf = {};
    // Leaf loops prefer volatile registers. Across helpers, keep the frame,
    // exit context and hot integer slots in AAPCS64 nonvolatile registers.
    const bool helpers = hasAlloc || hasTableOps;
    const int frameReg = helpers ? 19 : 0, ctxReg = helpers ? 20 : 1;
    const int saveBytes = 6 * 8;
    if(helpers) {
        if(!sqjit_a64_emit_prologue(&buf, saveBytes)) return false;
        for(int r = 23; r <= 28; ++r)
            if(!sqjit_a64_emit_str_x(&buf, r, 31, (r - 23) * 8)) return false;
    }
    // X9-X11 and D0-D1 are scratch.
    // Each slot has a fixed location per representation across all edges.
    // Unassigned slots spill to the private frame, never to the live VM.
    struct Slot { int gp = -1, fp = -1, ints = 0, floats = 0; };
    std::vector<Slot> slots(totalFrameSlots);
    // Array traversals carry a base and often a length across each
    // inlined call. Use more registers for those leaf loops. Keep the
    // compact allocation for linked-object walks and for helper calls.
    const bool wide = !helpers && usesArrays;
    std::vector<int> order;
    for(int i = 0; i < totalFrameSlots; ++i) order.push_back(i);
    for(const auto &u : units) {
        for(int pc = u.first; pc < u.last; ++pc) {
            if(!u.reachable[pc]) continue;
            for(int k = 0; k < u.proto->_stacksize; ++k) {
                if(!u.analysis.facts[pc].reads.test(k)) continue;
                Slot &s = slots[u.baseSlot + k];
                const auto kind = u.inState[pc][k].kind;
                if(kind == GT_FLOAT) ++s.floats;
                else if(!wide || kind == GT_INT || kind == GT_BOOL || kind == GT_INST ||
                        kind == GT_TABLE || kind == GT_ARRAY) ++s.ints;
            }
        }
    }
    slots[counterSlot].ints += 4;
    slots[boundSlot].ints += 4;
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return slots[a].ints > slots[b].ints; });
    int next = helpers ? 23 : 2;
    for(int k : order) {
        if(!slots[k].ints || next >= (helpers || wide ? 29 : 18)) break;
        if(next == 9) next = 12;
        if(next == 18) next = 19; // X18 is reserved by the platform ABI.
        slots[k].gp = next++;
    }
    // Inlined calls can exhaust the volatile pool. Save only the extra
    // pairs used by a leaf body, once outside the loop. All exits share
    // the same restore sequence after publishing the live slots.
    const int savedPairs = helpers || next <= 19 ? 0 : (next - 18) / 2;
    for(int k = 0; k < savedPairs; ++k) {
        const unsigned r = 19 + 2*k;
        if(!sqjit_a64_emit_u32(&buf, 0xa9bf03e0u | ((r+1) << 10) | r)) return false; // stp [sp, #-16]!
    }
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return slots[a].floats > slots[b].floats; });
    next = helpers ? 32 : 2;
    for(int k : order) {
        if(next == 8) next = 16;
        if(!slots[k].floats || next >= 32) break;
        slots[k].fp = next++;
    }

    // An emission error discards the entire body before installation.
    bool ok = true;
    auto gp = [&](int k, int tmp) {
        if(slots[k].gp >= 0) return slots[k].gp;
        ok &= sqjit_a64_emit_ldr_x(&buf, tmp, frameReg, k * 8);
        return tmp;
    };
    auto put = [&](int k, int src) {
        const int r = slots[k].gp;
        return r < 0 ? sqjit_a64_emit_str_x(&buf, src, frameReg, k * 8) :
            r == src || sqjit_a64_emit_mov_reg(&buf, r, src);
    };
    auto fp = [&](int k, int tmp) {
        if(slots[k].fp >= 0) return slots[k].fp;
        ok &= sqjit_a64_emit_ldr_float(&buf, tmp, frameReg, k * 8);
        return tmp;
    };
    auto moveFp = [&](int dst, int src) {
        return dst == src || sqjit_a64_emit_u32(&buf, 0x1e604000u | (src << 5) | dst); // fmov Dd, Dn
    };
    auto putFp = [&](int k, int src) {
        const int r = slots[k].fp;
        return r < 0 ? sqjit_a64_emit_str_float(&buf, src, frameReg, k * 8) : moveFp(r, src);
    };
    auto copy = [&](int dst, int src, GKind kind) {
        if(kind == GT_FLOAT) return putFp(dst, fp(src, 0));
        if(kind == GT_NULL) return put(dst, 31);
        if(kind == GT_KEY || kind == GT_CLASS || kind == GT_CLOSURE || kind == GT_BORROWED ||
           kind == GT_LENGTH || kind == GT_TOFLOAT) return true; // Resolved statically.
        return (kind == GT_INT || kind == GT_BOOL || kind == GT_INST || kind == GT_ARRAY || kind == GT_TABLE) &&
            put(dst, gp(src, 9));
    };
    auto call = [&](uintptr_t fn) {
        return sqjit_a64_emit_mov_imm_x(&buf, 16, fn) && sqjit_a64_emit_blr_x16(&buf);
    };
    // A borrowed local can outlive the last heap link to its target. Keep
    // each displaced reference and each new allocation until the trip ends.
    // Only scalar values and invariant roots survive a backedge. prepare()
    // excludes observable finalizers and weak references in these graphs.
    const bool retain = hasAlloc || hasTableWrites || (hasPtrWrites && !batchLinks());
    int holds = 0;
    auto hold = [&](int reg, bool nullable) {
        if(!retain) return false;
        ++holds;
        // Skip null links so they never enter the release loop.
        if(nullable && !sqjit_a64_emit_u32(&buf, 0xb4000040u | reg)) return false; // cbz Xt, +8
        return sqjit_a64_emit_u32(&buf, 0xf8008400u | (21 << 5) | reg); // str Xt, [x21], #8
    };
    auto drain = [&]() {
        if(!holds) return true;
        SQInteger empty;
        return sqjit_a64_emit_cmp_reg(&buf, 21, 22) &&
            sqjit_a64_emit_bcond_placeholder(&buf, SQ_JIT_A64_EQ, &empty) &&
            sqjit_a64_emit_mov_reg(&buf, 0, 22) && sqjit_a64_emit_mov_reg(&buf, 1, 21) &&
            call((uintptr_t)gl_release_edges) && sqjit_a64_emit_mov_reg(&buf, 21, 22) &&
            sqjit_a64_patch_branch(&buf, empty, buf.size, true, SQ_JIT_A64_EQ);
    };
    if(retain && (!sqjit_a64_emit_add_imm(&buf, 22, frameReg, totalFrameSlots * 8) ||
                  !sqjit_a64_emit_mov_reg(&buf, 21, 22))) return false;
    const auto &entry = units[0].entryArgs;
    for(int k = 0; k < root->_stacksize; ++k) {
        const auto &s = slots[k];
        if(entry[k].kind == GT_FLOAT) {
            if(s.fp >= 0 && !sqjit_a64_emit_ldr_float(&buf, s.fp, frameReg, k * 8)) return false;
        } else if(s.gp >= 0 && entry[k].kind != GT_UNKNOWN &&
                  !sqjit_a64_emit_ldr_x(&buf, s.gp, frameReg, k * 8)) return false;
    }
    // Fields occupy a contiguous range. Starting below D8 could cross
    // into the callee-saved D8-D15 range when several fields are live.
    const auto fields = floatFieldRegisters(std::max(16, next), 32);
    auto transferFields = [&](bool store) {
        if(fields.empty()) return true;
        const int addr = gp(rootSources.front().slot, 9);
        for(const auto &kv : fields) {
            int disp = offsetof(SQInstance, _values) + kv.first * sizeof(SQObjectPtr) +
                offsetof(SQObjectPtr, _unVal);
            if(store ? !sqjit_a64_emit_str_float(&buf, kv.second, addr, disp) :
                       !sqjit_a64_emit_ldr_float(&buf, kv.second, addr, disp)) return false;
        }
        return ok;
    };
    if(!transferFields(false)) return false;
    // The entry guard establishes counter < bound. Only backedges retest.
    SQInteger top = buf.size;
    // Side exits return a one-based error site. The cold stubs below share
    // the output stores with the normal exit, including spilled carry slots.
    struct Fault { SQInteger at; unsigned cond; };
    std::vector<Fault> faults;
    auto fault = [&](ErrKind kind, SQString *key, unsigned cond) {
        SQInteger at;
        if(!hasSideExit || !sqjit_a64_emit_bcond_placeholder(&buf, cond, &at)) return false;
        faults.push_back({at, cond});
        errSites.push_back({kind, key});
        return true;
    };
    auto present = [&](int ptr, ErrKind kind, SQString *key) {
        return sqjit_a64_emit_cmp_imm(&buf, ptr, 0) && fault(kind, key, SQ_JIT_A64_EQ);
    };
    auto flag = [&](unsigned reg) {
        static_assert(offsetof(ExecCtx, didMutate) < 4096, "STRB offset");
        return sqjit_a64_emit_u32(&buf, 0x39000000u | (ctxReg << 5) | (offsetof(ExecCtx, didMutate) << 10) | reg);
    };
    auto mutated = [&]() {
        return !hasSideExit || (sqjit_a64_emit_mov_imm_x(&buf, 10, 1) && flag(10));
    };
    if(hasSideExit) {
        if(!flag(31) || !sqjit_a64_emit_str_x(&buf, gp(counterSlot, 9), ctxReg,
                                              offsetof(ExecCtx, savedCounter))) return false;
        for(size_t n = 0; n < carrySlots.size(); ++n) {
            int k = carrySlots[n];
            int off = offsetof(ExecCtx, savedCarry) + n * 8;
            if(entry[k].kind == GT_FLOAT) {
                if(!sqjit_a64_emit_str_float(&buf, fp(k, 0), ctxReg, off)) return false;
            } else if(!sqjit_a64_emit_str_x(&buf, gp(k, 9), ctxReg, off)) return false;
        }
    }
    std::function<bool(int,int)> emitUnit = [&](int uid, int result) {
        const auto &u = units[uid];
        auto *p = u.proto;
        const int base = u.baseSlot;
        std::vector<SQInteger> labels(u.last + 1, -1);
        std::vector<SQJitA64Reloc> jumps;
        auto branch = [&](int target, int cond) {
            if(target < u.first || target > u.last) return false;
            SQInteger at;
            if(cond < 0 ? !sqjit_a64_emit_b_placeholder(&buf, &at) :
                          !sqjit_a64_emit_bcond_placeholder(&buf, cond, &at)) return false;
            jumps.push_back({at, target, (unsigned char)cond, cond >= 0});
            return true;
        };
        auto literal = [&](int dst, int idx) {
            const auto &v = p->_literals[idx];
            if(sq_type(v) == OT_STRING) return true;
            if(sq_type(v) == OT_NULL) return put(base + dst, 31);
            if(sq_type(v) == OT_FLOAT)
                return sqjit_a64_emit_mov_imm_x(&buf, 9, floatBits(_float(v))) &&
                    sqjit_a64_emit_u32(&buf, 0x9e670120u) && putFp(base + dst, 0); // fmov d0,x9
            return sq_type(v) == OT_INTEGER && sqjit_a64_emit_mov_imm_x(&buf, 9, _integer(v)) &&
                put(base + dst, 9);
        };
        for(int pc = u.first; pc < u.last; ++pc) {
            if(!u.reachable[pc]) continue;
            labels[pc] = buf.size;
            const auto &i = p->_instructions[pc];
            const auto &st = u.inState[pc];
            const int d = i._arg0, a = i._arg1, b = i._arg2, c = i._arg3;
            const int dst = base + d;
            const SQOpcode op = (SQOpcode)i.op;
            // Inlined units may contain loops. A finite release buffer
            // requires every emitted store to run at most once per trip.
            if(retain && (op == _OP_JMP || op == _OP_JZ || op == _OP_JCMP) && a < 0) return false;
            auto number = [&](int k, int tmp) {
                if(st[k].kind == GT_FLOAT) return fp(base + k, tmp);
                int src = gp(base + k, 9 + tmp);
                ok &= sqjit_a64_emit_scvtf_float_x(&buf, tmp, src);
                return tmp;
            };
            switch(op) {
            case _OP_LINE: break;
            case _OP_LOADINT: case _OP_LOADBOOL:
                if(!sqjit_a64_emit_mov_imm_x(&buf, 9, a) || !put(dst, 9)) return false;
                break;
            case _OP_LOAD:
                if(!literal(d, a)) return false;
                break;
            case _OP_DLOAD:
                if(!literal(d, a) || !literal(b, c)) return false;
                break;
            case _OP_LOADNULLS:
                for(int k = 0; k < a; ++k) if(!put(dst + k, 31)) return false;
                break;
            case _OP_MOVE: case _OP_DMOVE:
                if(!copy(dst, base + a, st[a].kind) ||
                   (op == _OP_DMOVE && !copy(base + b, base + c, st[c].kind))) return false;
                break;
            case _OP_NEG: case _OP_BWNOT:
                if(st[a].kind == GT_FLOAT) {
                    if(!sqjit_a64_emit_fneg_float(&buf, 0, fp(base + a, 0)) || !putFp(dst, 0)) return false;
                } else {
                    int src = gp(base + a, 9);
                    if(!sqjit_a64_emit_u32(&buf, (op == _OP_NEG ? 0xcb0003e9u : 0xaa2003e9u) |
                                           (src << 16)) || !put(dst, 9)) return false;
                }
                break;
            case _OP_INCL: case _OP_PINCL: {
                int src = gp(base + a, 9);
                if(op == _OP_PINCL && !put(dst, src)) return false;
                if(c == 1) {
                    if(!sqjit_a64_emit_add_imm(&buf, src, src, 1)) return false;
                } else if(c != 255 || !sqjit_a64_emit_sub_imm(&buf, src, src, 1)) return false;
                if(!put(base + a, src)) return false;
                break;
            }
            case _OP_MOD: {
                const int left = gp(base + b, 9);
                const auto divisor = sqjit_a64_precise_positive_divisor(p, u.analysis, pc, a);
                if(divisor) {
                    if((left != 9 && !sqjit_a64_emit_mov_reg(&buf, 9, left)) ||
                       !sqjit_a64_emit_divmod_constant(&buf, divisor, true)) return false;
                } else {
                    // A zero divisor can throw after a store. Only accept a
                    // loop invariant checked before the first iteration.
                    if(uid != 0 || u.analysis.loop_written[header].test(a) ||
                       std::find(carrySlots.begin(), carrySlots.end(), a) == carrySlots.end()) return false;
                    positiveDivisors.set(a);
                    const int right = gp(a, 10);
                    if(b == counterSlot && powerOfTwoDivisors.test(a)) {
                        if(!sqjit_a64_emit_sub_imm(&buf, 11, right, 1) ||
                           !sqjit_a64_emit_bitwise_reg(&buf, BW_AND, 9, left, 11)) return false;
                    } else if(!sqjit_a64_emit_sdiv_reg(&buf, 11, left, right) ||
                              !sqjit_a64_emit_msub_reg(&buf, 9, 11, right, left)) return false;
                }
                if(!put(dst, 9)) return false;
                break;
            }
            case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_BITW:
                if(st[a].kind == GT_FLOAT || st[b].kind == GT_FLOAT) {
                    int left = number(b, 0), right = number(a, 1);
                    int out = slots[dst].fp < 0 ? 0 : slots[dst].fp;
                    if(!sqjit_a64_emit_fop_float(&buf, op, out, left, right) || !putFp(dst, out)) return false;
                } else {
                    int left = gp(base + b, 9), right = gp(base + a, 10);
                    int out = slots[dst].gp < 0 ? 9 : slots[dst].gp;
                    bool emitted = op == _OP_ADD ? sqjit_a64_emit_add_reg(&buf, out, left, right) :
                        op == _OP_SUB ? sqjit_a64_emit_sub_reg(&buf, out, left, right) :
                        op == _OP_MUL ? sqjit_a64_emit_mul_reg(&buf, out, left, right) :
                        op == _OP_BITW && sqjit_a64_emit_bitwise_reg(&buf, c, out, left, right);
                    if(!emitted || !put(dst, out)) return false;
                }
                break;
            case _OP_JMP:
                if(!branch(pc + 1 + a, -1)) return false;
                break;
            case _OP_JZ: case _OP_NOT: {
                const int src = op == _OP_JZ ? d : a;
                if(st[src].kind == GT_FLOAT) {
                    if(!sqjit_a64_emit_u32(&buf, 0x1e602008u | (fp(base + src, 0) << 5))) return false;
                } else if(!sqjit_a64_emit_cmp_imm(&buf, gp(base + src, 9), 0)) return false;
                if(op == _OP_JZ) {
                    if(!branch(pc + 1 + a, SQ_JIT_A64_EQ)) return false;
                } else if(!sqjit_a64_emit_cset(&buf, 9, SQ_JIT_A64_EQ) || !put(dst, 9)) return false;
                break;
            }
            case _OP_EQ: case _OP_NE: case _OP_JCMP: case _OP_CMP: {
                bool equal = op == _OP_EQ || op == _OP_NE;
                bool imm = equal && c;
                int r = op == _OP_JCMP ? d : a;
                bool lf = st[b].kind == GT_FLOAT;
                bool rf = imm ? sq_type(p->_literals[a]) == OT_FLOAT : st[r].kind == GT_FLOAT;
                unsigned cc = op == _OP_NE ? SQ_JIT_A64_EQ : SQ_JIT_A64_NE;
                if(lf || rf) {
                    if(!moveFp(0, number(b, 0))) return false;
                    if(imm) {
                        const auto &v = p->_literals[a];
                        if(!sqjit_a64_emit_mov_imm_x(&buf, 9, floatBits(tofloat(v))) ||
                           !sqjit_a64_emit_u32(&buf, 0x9e670121u)) return false; // fmov d1,x9
                    } else if(!moveFp(1, number(r, 1))) return false;
                    if(equal) {
                        if(!sqjit_a64_emit_fcmp_float(&buf, 0, 1)) return false;
                    } else if(lf && rf) {
                        if(!sqjit_a64_emit_float_compare(&buf, (CmpOP)c, &cc)) return false;
                    } else {
                        // Mixed comparison uses numeric equality, including signed zero.
                        if(!sqjit_a64_emit_fcmp_float(&buf, 0, 1)) return false;
                        cc = c == CMP_L ? SQ_JIT_A64_PL : c == CMP_GE ? SQ_JIT_A64_MI :
                             c == CMP_LE ? SQ_JIT_A64_HI : SQ_JIT_A64_LS;
                    }
                } else {
                    int lhs = gp(base + b, 9), rhs = 10;
                    if(imm && sq_type(p->_literals[a]) == OT_NULL) rhs = 31;
                    else if(imm) {
                        const auto &v = p->_literals[a];
                        if(sq_type(v) != OT_INTEGER || !sqjit_a64_emit_mov_imm_x(&buf, 10, _integer(v))) return false;
                    } else rhs = gp(base + r, 10);
                    if(!sqjit_a64_emit_cmp_reg(&buf, lhs, rhs) ||
                       (!equal && !sqjit_a64_cmp_false_cond((CmpOP)c, &cc))) return false;
                }
                if(op == _OP_JCMP) {
                    if(!branch(pc + 1 + a, cc)) return false;
                } else if(!sqjit_a64_emit_cset(&buf, 9, cc ^ 1) || !put(dst, 9)) return false;
                break;
            }
            case _OP_PREPCALL: case _OP_PREPCALLK:
                // The plan revalidates every method and intrinsic at entry.
                if(st[b].nullable) {
                    SQString *key = op == _OP_PREPCALLK ? _string(p->_literals[a]) : st[a].key;
                    if(!key || !present(gp(base + b, 9), ERR_NULL_GET, key)) return false;
                }
                if(!copy(base + c, base + b, st[b].kind)) return false;
                break;
            case _OP_EXISTS: case _OP_NEWSLOT: case _OP_DELETE:
            case _OP_GET: case _OP_GETK: case _OP_SET: {
                int recv = op == _OP_GETK ? b : a;
                const GType &self = st[recv];
                const int ptr = gp(base + recv, 11);
                SQInteger offset = offsetof(SQObjectPtr, _unVal);
                GKind kind;
                if(self.kind == GT_TABLE) {
                    if(!helpers || !sqjit_a64_emit_mov_reg(&buf, 0, ptr)) return false;
                    if(op == _OP_GETK) {
                        if(!sqjit_a64_emit_mov_imm_x(&buf, 1, _integer(p->_literals[a]))) return false;
                    } else if(!sqjit_a64_emit_mov_reg(&buf, 1, gp(base + b, 9))) return false;
                    if(op == _OP_NEWSLOT) {
                        if(!sqjit_a64_emit_mov_reg(&buf, 2, gp(base + c, 9)) ||
                           !call((uintptr_t)gl_table_replace_int) || !hold(0, true) || !mutated() ||
                           (d != 255 && !copy(dst, base + c, GT_INST))) return false;
                    } else if(op == _OP_EXISTS) {
                        if(!call((uintptr_t)gl_table_lookup_int) || !sqjit_a64_emit_cmp_imm(&buf, 0, 0) ||
                           !sqjit_a64_emit_cset(&buf, 9, SQ_JIT_A64_NE) || !put(dst, 9)) return false;
                    } else {
                        const bool remove = op == _OP_DELETE;
                        if(!sqjit_a64_emit_str_x(&buf, 1, ctxReg, offsetof(ExecCtx, errKey)) ||
                           !call((uintptr_t)(remove ? gl_table_delete_int : gl_table_lookup_int)) ||
                           !present(0, ERR_INT_KEY, nullptr) ||
                           (remove && (!hold(0, false) || !mutated())) || (d != 255 && !put(dst, 0))) return false;
                    }
                    break;
                }
                if(self.kind == GT_ARRAY) {
                    SQInteger limit = indexLimit(u, pc);
                    int index = 9;
                    if(op == _OP_GETK) {
                        if(!sqjit_a64_emit_mov_imm_x(&buf, index, _integer(p->_literals[a]))) return false;
                    } else index = gp(base + b, 9);
                    if((limit < 0 || limit >= requiredLength) && (uid || !cyclicReads.test(pc))) {
                        if(!sqjit_a64_emit_ldr_x(&buf, 10, ptr, SQArray::RawSizeOffset()) ||
                           !sqjit_a64_emit_str_x(&buf, index, ctxReg, offsetof(ExecCtx, errKey)) ||
                           !sqjit_a64_emit_cmp_reg(&buf, index, 10) ||
                           !fault(ERR_INT_KEY, nullptr, SQ_JIT_A64_HS)) return false;
                    }
                    if(!sqjit_a64_emit_ldr_x(&buf, 11, ptr, SQArray::RawValuesOffset()) ||
                       !sqjit_a64_emit_add_reg_lsl(&buf, 11, 11, index, 4)) return false;
                    kind = self.element;
                } else {
                    if(self.kind == GT_BORROWED && op != _OP_SET) break;
                    if(self.kind != GT_INST) return false;
                    auto *key = op == _OP_GETK ? _string(p->_literals[a]) : st[b].key;
                    if(!key) return false;
                    if(self.nullable && !present(ptr, op == _OP_SET ? ERR_NULL_SET : ERR_NULL_GET, key))
                        return false;
                    const auto *member = self.cls->_members->GetRawSlot(SQObjectPtr(key));
                    if(!member || !_isfield(*member)) {
                        if(op == _OP_SET) return false;
                        break; // A guarded method or global.
                    }
                    int index = (int)_member_idx(*member);
                    auto field = fields.find(index);
                    if(field != fields.end()) {
                        if(op == _OP_SET) {
                            if(!moveFp(field->second, fp(base + c, 0)) ||
                               (d != 255 && !putFp(dst, field->second))) return false;
                        } else if(!putFp(dst, field->second)) return false;
                        break;
                    }
                    kind = schemas.at(self.cls).fields.at(index).type.kind;
                    offset += offsetof(SQInstance, _values) + index * sizeof(SQObjectPtr);
                }
                if(op == _OP_SET) {
                    const auto &value = st[c];
                    if(value.isPtrVal()) {
                        if(kind != GT_INST && kind != GT_NULL) return false;
                        const int src = value.kind == GT_NULL ? 31 : gp(base + c, 9);
                        if(!batchLinks()) {
                            if(!sqjit_a64_emit_ldr_x(&buf, 10, ptr, offset) || !hold(10, true)) return false;
                            if(value.kind == GT_INST) {
                                SQInteger skip;
                                const int refs = offsetof(SQInstance, _uiRef);
                                if(value.nullable && (!sqjit_a64_emit_cmp_imm(&buf, src, 0) ||
                                   !sqjit_a64_emit_bcond_placeholder(&buf, SQ_JIT_A64_EQ, &skip))) return false;
                                if(!sqjit_a64_emit_ldr_x(&buf, 10, src, refs) ||
                                   !sqjit_a64_emit_add_imm(&buf, 10, 10, 1) ||
                                   !sqjit_a64_emit_str_x(&buf, 10, src, refs)) return false;
                                if(value.nullable &&
                                   !sqjit_a64_patch_branch(&buf, skip, buf.size, true, SQ_JIT_A64_EQ)) return false;
                            }
                        }
                        if(!sqjit_a64_emit_mov_imm_w(&buf, 10, value.kind == GT_NULL ? OT_NULL : OT_INSTANCE))
                            return false;
                        if(value.kind == GT_INST && value.nullable) {
                            SQInteger skip;
                            if(!sqjit_a64_emit_cmp_imm(&buf, src, 0) ||
                               !sqjit_a64_emit_bcond_placeholder(&buf, SQ_JIT_A64_NE, &skip) ||
                               !sqjit_a64_emit_mov_imm_w(&buf, 10, OT_NULL) ||
                               !sqjit_a64_patch_branch(&buf, skip, buf.size, true, SQ_JIT_A64_NE)) return false;
                        }
                        const int tag = offset - offsetof(SQObjectPtr, _unVal) + offsetof(SQObjectPtr, _type);
                        if(!sqjit_a64_emit_str_w(&buf, 10, ptr, tag) ||
                           !sqjit_a64_emit_str_x(&buf, src, ptr, offset)) return false;
                    } else {
                        if(!value.numeric() || kind != value.kind) return false;
                        if(kind == GT_FLOAT) {
                            if(!sqjit_a64_emit_str_float(&buf, fp(base + c, 0), ptr, offset)) return false;
                        } else if(!sqjit_a64_emit_str_x(&buf, gp(base + c, 9), ptr, offset)) return false;
                    }
                    if(!mutated()) return false;
                    if(d != 255 && !copy(dst, base + c, value.kind)) return false;
                } else {
                    const int addr = self.kind == GT_ARRAY ? 11 : ptr;
                    if(kind == GT_FLOAT) {
                        if(!sqjit_a64_emit_ldr_float(&buf, 0, addr, offset) || !putFp(dst, 0)) return false;
                    } else if(!sqjit_a64_emit_ldr_x(&buf, 9, addr, offset) || !put(dst, 9)) return false;
                }
                break;
            }
            case _OP_CALL: case _OP_TAILCALL: {
                int target = op == _OP_TAILCALL ? result : d == 255 ? -1 : dst;
                if(st[a].kind == GT_CLASS) {
                    if(!hasAlloc || op == _OP_TAILCALL) return false;
                    const int ctor = u.ctorUnit.at(pc);
                    if(ctor >= 0) {
                        const auto &child = units[ctor];
                        for(int k = 1; k < c; ++k)
                            if(!copy(child.baseSlot + k, base + b + k, st[b+k].kind)) return false;
                    }
                    if(!sqjit_a64_emit_mov_imm_x(&buf, 0, (uintptr_t)u.ctorClass.at(pc)) ||
                       !call((uintptr_t)gl_create_instance) || !hold(0, false) ||
                       (target >= 0 && !put(target, 0))) return false;
                    if(ctor >= 0 && (!put(units[ctor].baseSlot, 0) || !emitUnit(ctor, -1))) return false;
                } else if(st[a].kind == GT_TOFLOAT) {
                    if(target >= 0 && !putFp(target, number(b, 0))) return false;
                } else if(st[a].kind == GT_LENGTH) {
                    if(target >= 0 && (!sqjit_a64_emit_ldr_x(&buf, 9, gp(base + b, 9), SQArray::RawSizeOffset()) ||
                                       !put(target, 9))) return false;
                } else {
                    auto it = u.callUnit.find(pc);
                    if(it == u.callUnit.end()) return false;
                    const auto &child = units[it->second];
                    for(int k = 0; k < c; ++k)
                        if(!copy(child.baseSlot + k, base + b + k, st[b+k].kind)) return false;
                    if(!emitUnit(it->second, target)) return false;
                }
                if(op == _OP_TAILCALL && !branch(u.last, -1)) return false;
                break;
            }
            case _OP_RETURN:
                if(result >= 0 && !(d == 255 ? put(result, 31) : copy(result, base + a, st[a].kind))) return false;
                if(pc + 1 < u.last && !branch(u.last, -1)) return false;
                break;
            default: return false;
            }
            if(!ok) return false;
        }
        labels[u.last] = buf.size;
        for(const auto &j : jumps) {
            if(labels[j.target_ip] < 0 ||
               !sqjit_a64_patch_branch(&buf, j.patch_offset, labels[j.target_ip], j.conditional, j.cond)) return false;
        }
        return true;
    };

    if(!emitUnit(0, -1) || !drain()) return false;
    int count = gp(counterSlot, 9), bound = gp(boundSlot, 10);
    SQInteger back;
    if(!ok || !sqjit_a64_emit_cmp_reg(&buf, count, bound) ||
       !sqjit_a64_emit_bcond_placeholder(&buf, SQ_JIT_A64_LT, &back) ||
       !sqjit_a64_patch_branch(&buf, back, top, true, SQ_JIT_A64_LT)) return false;
    if(!transferFields(true) || !sqjit_a64_emit_mov_imm_x(&buf, 11, 0)) return false;
    const SQInteger finish = buf.size;
    for(const auto &out : outputs) {
        int k = out.frameSlot;
        if(k < 0) continue;
        const auto &s = slots[k];
        if(out.kind == GT_FLOAT) {
            if(s.fp >= 0 && !sqjit_a64_emit_str_float(&buf, s.fp, frameReg, k * 8)) return false;
        } else if(s.gp >= 0 && !sqjit_a64_emit_str_x(&buf, s.gp, frameReg, k * 8)) return false;
    }
    if(helpers) {
        // After publishing the outputs X23 is free to hold the exit code
        // across cleanup. The success path already drained at the backedge.
        if(holds && !faults.empty()) {
            if(!sqjit_a64_emit_mov_reg(&buf, 23, 11) || !drain() ||
               !sqjit_a64_emit_mov_reg(&buf, 11, 23)) return false;
        }
        for(int r = 23; r <= 28; ++r)
            if(!sqjit_a64_emit_ldr_x(&buf, r, 31, (r - 23) * 8)) return false;
        if(!sqjit_a64_emit_restore(&buf, saveBytes)) return false;
    }
    for(int k = savedPairs; k > 0; --k) {
        const unsigned r = 19 + 2*(k-1);
        if(!sqjit_a64_emit_u32(&buf, 0xa8c103e0u | ((r+1) << 10) | r)) return false; // ldp [sp], #16
    }
    if(!sqjit_a64_emit_mov_reg(&buf, 0, 11) ||
       !sqjit_a64_emit_u32(&buf, 0xd65f03c0u)) return false;
    for(size_t n = 0; n < faults.size(); ++n) {
        SQInteger done;
        if(!sqjit_a64_patch_branch(&buf, faults[n].at, buf.size, true, faults[n].cond) ||
           !sqjit_a64_emit_mov_imm_x(&buf, 11, n + 1) ||
           !sqjit_a64_emit_b_placeholder(&buf, &done) ||
           !sqjit_a64_patch_branch(&buf, done, finish, false, 0)) return false;
    }
    frame.assign(totalFrameSlots + holds, 0);
    bodyBytes = buf.size;
    return body.Install(buf.bytes, buf.size);
}
