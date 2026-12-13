static void gl_release_instance(SQInstance *inst)
{
    if(inst) inst->Release();
}

static SQInstance *gl_create_instance(SQClass *cls)
{
    SQInstance *inst = cls->CreateInstance();
    if(inst) inst->_uiRef = 1; // Owned by destination local slot.
    return inst;
}

static void gl_table_newslot_int(SQTable *tbl, SQInteger key, SQInstance *val)
{
    SQObjectPtr k(key), v(val);
    tbl->NewSlot(k, v);
}

static SQInstance *gl_table_delete_int(SQTable *tbl, SQInteger key)
{
    SQObjectPtr k(key), tmp;
    if(!tbl->Get(k, tmp) || sq_type(tmp) != OT_INSTANCE) return nullptr;
    SQInstance *inst = _instance(tmp);
    __ObjAddRef(inst); // Ownership transfers to _OP_DELETE destination slot.
    tbl->Remove(k);
    return inst;
}

static SQInteger gl_table_remove_int_void(SQTable *tbl, SQInteger key)
{
    SQObjectPtr k(key);
    SQObjectPtr *slot = tbl->GetRawSlot(k);
    if(!slot || sq_type(*slot) != OT_INSTANCE) return 0;
    tbl->Remove(k);
    return 1;
}

// Included inside the graph compiler namespace after the type and guard definitions.
bool GraphLoop::lower() {
    SQJitNativeCodeBuffer buf;
    auto *b = &buf;
    auto byte = [&](unsigned char x) { return sqjit_native_emit_u8(b, x); };
    auto emitBytes = [&](std::initializer_list<unsigned char> xs) {
        for(unsigned char x : xs) if(!byte(x)) return false;
        return true;
    };
    auto emitI32 = [&](int32_t v) { return sqjit_native_emit_i32(b, v); };
    auto emitI64 = [&](int64_t v) { return sqjit_native_emit_i64(b, v); };

    const bool ownedMode = (hasPtrWrites && !batchLinks()) || hasAlloc || hasTableWrites;
    const bool needCalls = ownedMode || hasTableOps;

    // Field loads below use the tag at offset zero and the payload at eight.
    // The caller has already checked the hash node layout.
    if(sizeof(SQObjectPtr) != 16 || offsetof(SQObject, _unVal) != 8)
        return false;

    // Precompute which local slots in each unit can hold an owned GT_INST.
    std::vector<std::vector<bool>> unitOwnedInst(units.size());
    if(ownedMode) {
        for(size_t uid = 0; uid < units.size(); ++uid) {
            const Unit &u = units[uid];
            const SQFunctionProto *p = u.proto;
            auto &so = unitOwnedInst[uid];
            so.assign(p->_stacksize, false);
            if(uid > 0) {
                for(size_t i = 0; i < u.entryArgs.size() && (int)i < p->_stacksize; ++i)
                    if(u.entryArgs[i].kind == GT_INST) so[i] = true;
            }
            for(int pc = u.first; pc < u.last; ++pc) {
                if(!u.reachable[pc]) continue;
                const auto &st = u.inState[pc];
                for(int sl = 0; sl < p->_stacksize; ++sl)
                    if(st[sl].kind == GT_INST && (uid > 0 || !isRootSlot(sl))) so[sl] = true;
                const auto &ins = p->_instructions[pc];
                int op = ins.op, d = ins._arg0, a = ins._arg1, c = ins._arg3, argB = ins._arg2;
                auto mark = [&](int sl) {
                    if(sl >= 0 && sl < p->_stacksize && (uid > 0 || !isRootSlot(sl))) so[sl] = true;
                };
                if(op == _OP_MOVE && st[a].kind == GT_INST) mark(d);
                else if(op == _OP_DMOVE) {
                    if(st[a].kind == GT_INST) mark(d);
                    if(st[c].kind == GT_INST) mark(argB);
                } else if(op == _OP_PREPCALLK || op == _OP_PREPCALL) {
                    if(st[argB].kind == GT_INST) mark(c);
                } else if(op == _OP_GET || op == _OP_GETK) {
                    int rv = op == _OP_GET ? a : argB;
                    if(st[rv].kind == GT_TABLE) mark(d);
                    else if(st[rv].kind == GT_INST) {
                        SQString *ks = op == _OP_GETK ? _string(p->_literals[a]) : st[argB].key;
                        if(ks) {
                            const SQObjectPtr *m = st[rv].cls->_members->GetRawSlot(SQObjectPtr(ks));
                            if(m && _isfield(*m) && schemas[st[rv].cls].fields[(int)_member_idx(*m)].type.kind == GT_INST)
                                mark(d);
                        }
                    }
                } else if(op == _OP_SET && d != 255 && st[c].kind == GT_INST) mark(d);
                else if(op == _OP_NEWSLOT && d != 255 && st[c].kind == GT_INST) mark(d);
                else if(op == _OP_DELETE && d != 255) mark(d);
                else if(op == _OP_CALL && d != 255) {
                    if(u.ctorClass.count(pc)) mark(d);
                    else if(u.callUnit.count(pc) && units[u.callUnit.at(pc)].retType.kind == GT_INST) mark(d);
                }
            }
            bool anyOwned = false;
            for(bool x : so) anyOwned |= x;
            if(anyOwned) {
                units[uid].instBaseSlot = totalFrameSlots;
                for(int sl = 0; sl < p->_stacksize; ++sl)
                    if(so[sl]) allOwnedInstSlots.push_back(totalFrameSlots + sl);
                totalFrameSlots += (int)p->_stacksize;
            }
        }
    }

    // Pin frequently used frame slots. Calls need preserved registers.
    std::vector<int> slotFreq(totalFrameSlots, 0), floatFreq(totalFrameSlots, 0);
    std::vector<int> weightByUnit(units.size(), 8);
    std::vector<int> argSource(totalFrameSlots, -1);
    for(size_t uid = 0; uid < units.size(); ++uid) {
        const auto &u = units[uid];
        const auto *p = u.proto;
        int weight = (uid == 0) ? 4 : weightByUnit[uid];
        std::vector<bool> inInnerLoop(p->_ninstructions, false);
        for(int pc = u.first; pc < u.last; ++pc) {
            const auto &ins = p->_instructions[pc];
            if((ins.op == _OP_JMP || ins.op == _OP_JZ || ins.op == _OP_JCMP) && ins._arg1 < 0) {
                int tgt = pc + 1 + ins._arg1;
                for(int k = std::max(u.first, tgt); k <= pc; ++k) inInnerLoop[k] = true;
            }
        }
        for(int pc = u.first; pc < u.last; ++pc) {
            if(!u.reachable[pc]) continue;
            int w = inInnerLoop[pc] ? 64 : weight;
            const auto &ins = p->_instructions[pc];
            auto bump = [&](int s) {
                if(s < 0 || s >= p->_stacksize) return;
                const GType &type = u.inState[pc][s];
                if(type.kind == GT_FLOAT) floatFreq[u.baseSlot + s] += w;
                else if(type.isScalarVal() || type.isPtrVal() || type.container())
                    slotFreq[u.baseSlot + s] += w;
            };
            if(usesArrays) {
                auto call = u.callUnit.find(pc);
                if(call != u.callUnit.end()) {
                    const int child = call->second;
                    auto &callee = units[child];
                    weightByUnit[child] = std::max(weightByUnit[child], w);
                    // A read-only parameter can share its caller's register.
                    // Do not alias any argument that the callee overwrites.
                    SQSlotSet writes;
                    for(int i = callee.first; i < callee.last; ++i)
                        if(callee.reachable[i]) writes |= callee.analysis.facts[i].writes;
                    for(int i = 0; i < ins._arg3; ++i) {
                        if(writes.test(i)) continue;
                        auto &source = argSource[callee.baseSlot + i];
                        source = source == -1 ? u.baseSlot + ins._arg2 + i : -2;
                    }
                }
                // Immediate values, literal indices and jump distances are
                // not registers. Count only the actual input operands.
                for(int sl = 0; sl < p->_stacksize; ++sl)
                    if(u.analysis.facts[pc].reads.test(sl)) bump(sl);
                continue;
            }
            if(ins._arg0 < p->_stacksize) bump(ins._arg0);
            if(ins._arg1 >= 0 && ins._arg1 < p->_stacksize) bump(ins._arg1);
            if(ins._arg2 >= 0 && ins._arg2 < p->_stacksize) bump(ins._arg2);
            if(ins.op == _OP_CALL || ins.op == _OP_TAILCALL) {
                for(int i = 0; i < ins._arg3; ++i) bump(ins._arg2 + i);
            }
        }
    }
    for(int i = totalFrameSlots - 1; i >= 0; --i) {
        int src = argSource[i];
        if(src < 0) continue;
        slotFreq[src] += slotFreq[i];
        floatFreq[src] += floatFreq[i];
        slotFreq[i] = floatFreq[i] = 0;
    }
    slotFreq[counterSlot] += 500;
    slotFreq[boundSlot] += 500;
    for(int cs : carrySlots) {
        if(units[0].entryArgs[cs].kind == GT_FLOAT) floatFreq[cs] += 400;
        else slotFreq[cs] += 400;
    }

    // Hardware reg encoding: 5=rbp, 6=rsi, 8=r8, 9=r9, 10=r10, 11=r11, 12=r12, 13=r13, 14=r14.
    std::vector<int> pool;
    if(needCalls) pool = {12, 13, 14, 5};
    else if(batchLinks()) pool = {12, 13, 14, 5, 10, 11, 6}; // r8/r9 set nullable tags
    else pool = {12, 13, 14, 5, 8, 9, 10, 11, 6};

    std::vector<int> slotReg(totalFrameSlots, -1);
    std::vector<int> order(totalFrameSlots);
    for(int i = 0; i < totalFrameSlots; ++i) order[i] = i;
    // XMM0 and XMM1 are scratch. Use only volatile registers and never
    // keep one live across a call into C++. Reused bytecode slots can
    // change type, so integer access to a pinned double copies its bits.
    std::vector<int> xmm(totalFrameSlots, -1);
    if(!needCalls) {
        std::vector<int> candidates = order;
        std::sort(candidates.begin(), candidates.end(),
                  [&](int a, int b) { return floatFreq[a] > floatFreq[b]; });
        int next = 2;
        for(int sl : candidates) {
            if(next >= (SQJIT_ABI_WIN64 ? 6 : 16) || !floatFreq[sl]) break;
            if(floatFreq[sl] >= slotFreq[sl] || (usesArrays && floatFreq[sl] * 2 >= slotFreq[sl]))
                xmm[sl] = next++;
        }
    }
    std::sort(order.begin(), order.end(), [&](int a, int b) { return slotFreq[a] > slotFreq[b]; });
    size_t pIdx = 0;
    for(int sl : order) {
        if(pIdx >= pool.size() || slotFreq[sl] <= 0) break;
        if(xmm[sl] >= 0 || (needCalls && sl >= root->_stacksize)) continue;
        slotReg[sl] = pool[pIdx++];
    }

    for(int i = 0; i < totalFrameSlots; ++i) {
        int src = argSource[i];
        if(src < 0) continue;
        slotReg[i] = slotReg[src];
        xmm[i] = xmm[src];
        if(slotReg[i] < 0 && xmm[i] < 0) argSource[i] = -1;
    }
    // Helpers to load/store any frame slot (pinned GPR or [rbx + slot*8]).
    auto emitMovRegToGpr = [&](int dst, int src) -> bool {
        unsigned char rex = 0x48 | ((src >= 8) ? 4 : 0) | ((dst >= 8) ? 1 : 0);
        return emitBytes({rex, 0x89, (unsigned char)(0xc0 | ((src & 7) << 3) | (dst & 7))});
    };
    auto rex = [&](int reg, int rm, bool wide = false) {
        unsigned char prefix = 0x40 | (wide ? 8 : 0) | (reg >= 8 ? 4 : 0) | (rm >= 8 ? 1 : 0);
        return prefix == 0x40 || byte(prefix);
    };
    auto modrm = [](int reg, int rm) -> unsigned char { return 0xc0 | ((reg & 7) << 3) | (rm & 7); };
    auto movBits = [&](int fp, int gpr, bool toFloat) {
        return byte(0x66) && rex(fp, gpr, true) && byte(0x0f) && byte(toFloat ? 0x6e : 0x7e) &&
               byte(modrm(fp, gpr));
    };
    auto loadSlot = [&](int dstGpr, int fslot) -> bool {
        if(xmm[fslot] >= 0) return movBits(xmm[fslot], dstGpr, false);
        int r = slotReg[fslot];
        if(r >= 0) return emitMovRegToGpr(dstGpr, r);
        unsigned char rex = 0x48 | ((dstGpr >= 8) ? 4 : 0);
        int disp = fslot * 8;
        if(disp < 128)
            return emitBytes({rex, 0x8b, (unsigned char)(0x43 | ((dstGpr & 7) << 3)), (unsigned char)disp});
        return emitBytes({rex, 0x8b, (unsigned char)(0x83 | ((dstGpr & 7) << 3))}) && emitI32(disp);
    };
    auto storeSlot = [&](int fslot, int srcGpr) -> bool {
        if(xmm[fslot] >= 0) return movBits(xmm[fslot], srcGpr, true);
        int r = slotReg[fslot];
        if(r >= 0) return emitMovRegToGpr(r, srcGpr);
        unsigned char rex = 0x48 | ((srcGpr >= 8) ? 4 : 0);
        int disp = fslot * 8;
        if(disp < 128)
            return emitBytes({rex, 0x89, (unsigned char)(0x43 | ((srcGpr & 7) << 3)), (unsigned char)disp});
        return emitBytes({rex, 0x89, (unsigned char)(0x83 | ((srcGpr & 7) << 3))}) && emitI32(disp);
    };
    // SSE2 scalar operations keep doubles unboxed through inlined calls.
    // A mixed arithmetic operation converts only its integer operand.
    auto fpOp = [&](int opcode, int dst, int src, int prefix = 0xf2) {
        return (!prefix || byte(prefix)) && rex(dst, src) && byte(0x0f) &&
               byte(opcode) && byte(modrm(dst, src));
    };
    auto copyFp = [&](int dst, int src) { return dst == src || fpOp(0x28, dst, src, 0); };
    auto fpMem = [&](int reg, int addr, int disp, bool store) {
        // Only rax, rdx and rbx are used as memory bases here.
        return byte(0xf2) && rex(reg, addr) && byte(0x0f) && byte(store ? 0x11 : 0x10) &&
               byte((disp < 128 ? 0x40 : 0x80) | ((reg & 7) << 3) | addr) &&
               (disp < 128 ? byte(disp) : emitI32(disp));
    };
    auto loadFp = [&](int dst, int slot) {
        if(xmm[slot] >= 0) return copyFp(dst, xmm[slot]);
        if(slotReg[slot] >= 0) return movBits(dst, slotReg[slot], true);
        return fpMem(dst, 3, slot * 8, false);
    };
    auto fpSource = [&](int slot, int scratch) {
        if(xmm[slot] >= 0) return xmm[slot];
        return loadFp(scratch, slot) ? scratch : -1;
    };
    auto storeFp = [&](int slot, int src) {
        if(xmm[slot] >= 0) return copyFp(xmm[slot], src);
        if(slotReg[slot] >= 0) return movBits(src, slotReg[slot], false);
        return fpMem(src, 3, slot * 8, true);
    };
    auto copyFloatSlot = [&](int dst, int src) {
        if(xmm[src] >= 0) return storeFp(dst, xmm[src]);
        if(xmm[dst] >= 0) return loadFp(xmm[dst], src);
        return loadFp(0, src) && storeFp(dst, 0);
    };
    auto number = [&](int dst, int slot, GKind kind) {
        if(kind == GT_FLOAT) return loadFp(dst, slot);
        if(kind != GT_INT) return false;
        int reg = slotReg[slot];
        if(reg < 0) {
            if(!loadSlot(0, slot)) return false;
            reg = 0;
        }
        // Break the dependency on the previous high half of dst.
        return fpOp(0x57, dst, dst, 0) && byte(0xf2) && rex(dst, reg, true) &&
               emitBytes({0x0f, 0x2a, modrm(dst, reg)});
    };
    std::map<SQInteger, std::vector<SQInteger>> constants;
    auto fpLiteral = [&](int dst, SQFloat value, int opcode = 0x10) {
        SQInteger bits = floatBits(value);
        if(bits == 0 && opcode == 0x10) return fpOp(0x57, dst, dst, 0);
        if(!byte(0xf2) || !rex(dst, 0) || !byte(0x0f) || !byte(opcode) ||
           !byte(0x05 | ((dst & 7) << 3))) return false;
        constants[bits].push_back(buf.size);
        return emitI32(0);
    };
    // A scalar compare creates a mask in XMM0. For two doubles, <=
    // also accepts identical raw bits. PCMPEQQ retains that distinction
    // for opposite zeros and for NaNs with different payloads.
    std::map<SQInteger, std::vector<SQInteger>> masks;
    auto maskedConstant = [&](int opcode, SQInteger bits) {
        if(!emitBytes({0x66, 0x0f, (unsigned char)opcode, 0x05})) return false;
        masks[bits].push_back(buf.size);
        return emitI32(0);
    };
    auto selectDoubles = [&](int cmp, int left, int right, SQInteger yes, SQInteger no, int dst) {
        if(!copyFp(0, left) || !fpOp(0xc2, 0, right) || !byte(1)) return false; // cmpltsd
        if(cmp == CMP_G || cmp == CMP_LE) {
            if(!copyFp(1, right) || !byte(0x66) || !rex(1, left) ||
               !emitBytes({0x0f, 0x38, 0x29, modrm(1, left)}) || !fpOp(0x56, 0, 1, 0x66)) return false;
        }
        if(cmp == CMP_GE || cmp == CMP_G) std::swap(yes, no);
        return maskedConstant(0x54, yes ^ no) && (!no || maskedConstant(0x57, no)) && storeFp(dst, 0);
    };
    // Return the Jcc for the false edge. Branches consume these flags
    // directly, while a value comparison materializes the inverse SETcc.
    auto floatCompare = [&](int cmp, bool bothFloat, int lhs, int rhs) -> int {
        // SQVM::ObjCmp first tests raw identity for two floats. Otherwise
        // the result is negative only for ordered less-than. This matters
        // for signed zeros and for distinct NaN payloads.
        if(!fpOp(0x2e, rhs, lhs, 0x66)) return 0; // ucomisd rhs, lhs
        if(cmp == CMP_L || cmp == CMP_GE) return cmp == CMP_L ? 0x86 : 0x87;
        if(!bothFloat) return cmp == CMP_LE ? 0x82 : 0x83;
        if(!emitBytes({0x0f, 0x97, 0xc0}) || !movBits(lhs, 1, false) || !movBits(rhs, 2, false) ||
           !emitBytes({0x48, 0x39, 0xd1, 0x0f, 0x94, 0xc1, 0x08, 0xc8})) return 0;
        return cmp == CMP_LE ? 0x84 : 0x85;
    };
    auto floatEqual = [&](bool equal) {
        // Combine ordered and equal so NaN never equals itself.
        return emitBytes({0x66, 0x0f, 0x2e, 0xc1, 0x0f, 0x9b, 0xc0, 0x0f, 0x94, 0xc1, 0x20, 0xc8}) &&
               (equal || emitBytes({0x34, 0x01}));
    };
    auto storeSlotImm = [&](int fslot, int64_t val) -> bool {
        if(val == 0) {
            if(!emitBytes({0x31, 0xc0})) return false;
        } else if(val > 0 && val <= INT32_MAX) {
            if(!byte(0xb8) || !emitI32((int32_t)val)) return false;
        } else {
            if(!emitBytes({0x48, 0xb8}) || !emitI64(val)) return false;
        }
        return storeSlot(fslot, 0);
    };
    auto emitCallHelper = [&](uintptr_t fn) -> bool {
        return emitBytes({0x48, 0xb8}) && emitI64((int64_t)fn) && emitBytes({0xff, 0xd0});
    };

    auto emitJcc = [&](unsigned char cc, std::vector<SQInteger> &list) -> bool {
        if(!emitBytes({0x0f, cc})) return false;
        list.push_back(buf.size);
        return emitI32(0);
    };
    auto emitJmp = [&](std::vector<SQInteger> &list) -> bool {
        if(!byte(0xe9)) return false;
        list.push_back(buf.size);
        return emitI32(0);
    };
    auto patchList = [&](const std::vector<SQInteger> &list, SQInteger target) -> bool {
        for(SQInteger pos : list) {
            int32_t delta = (int32_t)(target - pos - 4);
            if(!sqjit_native_patch_i32(b, pos, delta)) return false;
        }
        return true;
    };

    // Error site table & cold error jump lists.
    std::vector<std::vector<SQInteger>> errJumps;
    std::vector<SQInteger> errKeyFromRcxJumps;
    int errNullSetSite = -1;
    int errIntKeySite = -1;
    auto getErrSite = [&](ErrKind kind, SQString *keyStr) -> int {
        for(size_t i = 0; i < errSites.size(); ++i) {
            if(errSites[i].kind == kind && errSites[i].keyStr == keyStr) return (int)i;
        }
        errSites.push_back({kind, keyStr});
        errJumps.emplace_back();
        return (int)errSites.size() - 1;
    };
    auto getNullSetJumps = [&]() -> std::vector<SQInteger> & {
        if(errNullSetSite < 0) errNullSetSite = getErrSite(ERR_NULL_SET, nullptr);
        return errJumps[errNullSetSite];
    };
    auto getIntKeyJumps = [&]() -> std::vector<SQInteger> & {
        if(errIntKeySite < 0) errIntKeySite = getErrSite(ERR_INT_KEY, nullptr);
        return errJumps[errIntKeySite];
    };
    auto emitMarkMutated = [&]() -> bool {
        if(!hasSideExit) return true;
        // mov byte [r15 + offsetof(ExecCtx, didMutate)], 1
        return emitBytes({0x41, 0xc6, 0x87}) && emitI32((int32_t)offsetof(ExecCtx, didMutate)) && byte(1);
    };

    // Shared cold releaseStub calls (`call rel32` patched after epilogue).
    std::vector<SQInteger> releaseCalls;
    const int32_t refOff = (int32_t)offsetof(SQRefCounted, _uiRef);

    // Release instance pointer in rax (may be null).
    // Calls compact shared releaseStub only when --_uiRef == 0.
    auto emitDecRefRax = [&]() -> bool {
        // test rax, rax; jz +skip
        if(!emitBytes({0x48, 0x85, 0xc0, 0x74, 0x00})) return false;
        SQInteger skipNull = buf.size - 1;
        if(refOff < 128) {
            if(!emitBytes({0x48, 0xff, 0x48, (unsigned char)refOff})) return false;
        } else {
            if(!emitBytes({0x48, 0xff, 0x88}) || !emitI32(refOff)) return false;
        }
        // jnz +5 (skip 5-byte call rel32)
        if(!emitBytes({0x75, 0x05, 0xe8})) return false;
        releaseCalls.push_back(buf.size);
        if(!emitI32(0)) return false;
        buf.Bytes()[skipNull] = (unsigned char)(buf.size - skipNull - 1);
        return true;
    };

    // IncRef instance pointer in rax (may be null). Clobbers nothing.
    auto emitIncRefRax = [&](bool knownNonNull) -> bool {
        SQInteger skipNull = -1;
        if(!knownNonNull) {
            if(!emitBytes({0x48, 0x85, 0xc0, 0x74, 0x00})) return false;
            skipNull = buf.size - 1;
        }
        if(refOff < 128) {
            if(!emitBytes({0x48, 0xff, 0x40, (unsigned char)refOff})) return false;
        } else {
            if(!emitBytes({0x48, 0xff, 0x80}) || !emitI32(refOff)) return false;
        }
        if(skipNull >= 0) buf.Bytes()[skipNull] = (unsigned char)(buf.size - skipNull - 1);
        return true;
    };

    // The caller has already acquired the reference in rax.
    // into local frame slot `fslot`, releasing any previous instance in `fslot`.
    auto storeOwnedSlotFromRax = [&](int fslot, bool oldMayHoldInst) -> bool {
        if(!ownedMode || !oldMayHoldInst) return storeSlot(fslot, 0);
        if(!loadSlot(2, fslot)) return false;            // rdx = old
        if(!storeSlot(fslot, 0)) return false;           // fslot = new
        if(!emitBytes({0x48, 0x89, 0xd0})) return false; // mov rax, rdx
        return emitDecRefRax();
    };

    // Probe the integer key in rcx against the table in rax. Return
    // the instance or zero in rax, preserving rcx and clobbering rdx and r8.
    auto emitInlineTableGet = [&]() -> bool {
        // mov r8, [rax + RawNodeCountOffset]
        if(!emitBytes({0x4c, 0x8b, 0x80}) || !emitI32((int32_t)SQTable::RawNodeCountOffset())) return false;
        // dec r8; and r8, rcx
        if(!emitBytes({0x49, 0xff, 0xc8, 0x49, 0x21, 0xc8})) return false;
        // mov rdx, [rax + RawNodesOffset]
        if(!emitBytes({0x48, 0x8b, 0x90}) || !emitI32((int32_t)SQTable::RawNodesOffset())) return false;
        // lea r8, [r8 + r8*4]; lea rdx, [rdx + r8*8]  (40 bytes per _HashNode)
        if(!emitBytes({0x4f, 0x8d, 0x04, 0x80, 0x4a, 0x8d, 0x14, 0xc2})) return false;
        SQInteger loopTop = buf.size;
        // cmp dword [rdx + 16], OT_INTEGER; jne next
        if(!emitBytes({0x81, 0x7a, 0x10}) || !emitI32((int32_t)OT_INTEGER)) return false;
        if(!emitBytes({0x75, 0x00})) return false;
        SQInteger jneNext1 = buf.size - 1;
        // cmp [rdx + 24], rcx; je found
        if(!emitBytes({0x48, 0x39, 0x4a, 0x18, 0x74, 0x00})) return false;
        SQInteger jeFound = buf.size - 1;
        SQInteger nextPos = buf.size;
        buf.Bytes()[jneNext1] = (unsigned char)(nextPos - jneNext1 - 1);
        // mov rdx, [rdx + 32]; test rdx, rdx; jnz loopTop
        if(!emitBytes({0x48, 0x8b, 0x52, 0x20, 0x48, 0x85, 0xd2})) return false;
        if(!emitBytes({0x0f, 0x85}) || !emitI32((int32_t)(loopTop - buf.size - 4))) return false;
        // Not found: xor eax, eax; jmp done
        if(!emitBytes({0x31, 0xc0, 0xeb, 0x00})) return false;
        SQInteger jmpDone = buf.size - 1;
        SQInteger foundPos = buf.size;
        buf.Bytes()[jeFound] = (unsigned char)(foundPos - jeFound - 1);
        // Found: mov rax, [rdx + 8] (val._unVal)
        if(!emitBytes({0x48, 0x8b, 0x42, 0x08})) return false;
        buf.Bytes()[jmpDone] = (unsigned char)(buf.size - jmpDone - 1);
        return true;
    };

    // Apply an immediate integer operation to rax.
    auto emitAluImm = [&](int op, int sub, int64_t imm) -> bool {
        if(imm < INT32_MIN || imm > INT32_MAX) return false;
        int32_t v = (int32_t)imm;
        bool isI8 = (v >= -128 && v <= 127);
        if(op == _OP_ADD) {
            if(isI8) return emitBytes({0x48, 0x83, 0xc0, (unsigned char)(int8_t)v});
            return emitBytes({0x48, 0x05}) && emitI32(v);
        }
        if(op == _OP_SUB) {
            if(isI8) return emitBytes({0x48, 0x83, 0xe8, (unsigned char)(int8_t)v});
            return emitBytes({0x48, 0x2d}) && emitI32(v);
        }
        if(op == _OP_MUL) {
            if(isI8) return emitBytes({0x48, 0x6b, 0xc0, (unsigned char)(int8_t)v});
            return emitBytes({0x48, 0x69, 0xc0}) && emitI32(v);
        }
        if(op == _OP_BITW) {
            switch(sub) {
            case BW_AND:
                if(isI8) return emitBytes({0x48, 0x83, 0xe0, (unsigned char)(int8_t)v});
                return emitBytes({0x48, 0x25}) && emitI32(v);
            case BW_OR:
                if(isI8) return emitBytes({0x48, 0x83, 0xc8, (unsigned char)(int8_t)v});
                return emitBytes({0x48, 0x0d}) && emitI32(v);
            case BW_XOR:
                if(isI8) return emitBytes({0x48, 0x83, 0xf0, (unsigned char)(int8_t)v});
                return emitBytes({0x48, 0x35}) && emitI32(v);
            case BW_SHIFTL: return emitBytes({0x48, 0xc1, 0xe0, (unsigned char)(v & 63)});
            case BW_SHIFTR: return emitBytes({0x48, 0xc1, 0xf8, (unsigned char)(v & 63)});
            case BW_USHIFTR: return emitBytes({0x48, 0xc1, 0xe8, (unsigned char)(v & 63)});
            default: return false;
            }
        }
        return false;
    };
    auto emitCmpImm = [&](int64_t imm) -> bool {
        if(imm == 0) return emitBytes({0x48, 0x85, 0xc0});
        if(imm >= -128 && imm <= 127) return emitBytes({0x48, 0x83, 0xf8, (unsigned char)(int8_t)imm});
        if(imm >= INT32_MIN && imm <= INT32_MAX) return emitBytes({0x48, 0x3d}) && emitI32((int32_t)imm);
        return emitBytes({0x48, 0xb9}) && emitI64(imm) && emitBytes({0x48, 0x39, 0xc8});
    };

    // ---- Prologue ----
    // Save rbp, rbx, r12, r13, r14, r15 (6 pushes = 48 bytes; +8 retaddr = 56 bytes).
    if(!emitBytes({0x55, 0x53, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57})) return false;
    if(!needCalls) {
        if(!emitBytes({0x56, 0x57})) return false; // save rsi, rdi (no C calls)
    } else {
        if(!emitBytes({0x48, 0x83, 0xec, 0x28})) return false; // 16B align + 32B Win64 shadow
    }
    // arg1 -> rbx (frame), arg2 -> r15 (ctx).
    if(SQJIT_ABI_WIN64) {
        if(!emitBytes({0x48, 0x89, 0xcb, 0x49, 0x89, 0xd7})) return false;
    } else {
        if(!emitBytes({0x48, 0x89, 0xfb, 0x49, 0x89, 0xf7})) return false;
    }
    // Load pinned outer-loop initial inputs from frame[0..root->_stacksize-1].
    for(int sl = 0; sl < root->_stacksize; ++sl) {
        if(xmm[sl] >= 0 && !fpMem(xmm[sl], 3, sl * 8, false)) return false;
        if(slotReg[sl] >= 0) {
            int r = slotReg[sl];
            unsigned char rex = 0x48 | ((r >= 8) ? 4 : 0);
            int disp = sl * 8;
            if(disp < 128) {
                if(!emitBytes({rex, 0x8b, (unsigned char)(0x43 | ((r & 7) << 3)), (unsigned char)disp})) return false;
            } else {
                if(!emitBytes({rex, 0x8b, (unsigned char)(0x83 | ((r & 7) << 3))}) || !emitI32(disp)) return false;
            }
        }
    }

    const int firstFree = std::max(2, *std::max_element(xmm.begin(), xmm.end()) + 1);
    const auto fields = floatFieldRegisters(firstFree, SQJIT_ABI_WIN64 ? 6 : 16);
    auto transferFields = [&](bool store) {
        if(fields.empty()) return true;
        if(!loadSlot(0, rootSources.front().slot)) return false;
        for(const auto &kv : fields) {
            int disp = offsetof(SQInstance, _values) + kv.first * sizeof(SQObjectPtr) + 8;
            if(!fpMem(kv.second, 0, disp, store)) return false;
        }
        return true;
    };
    if(!transferFields(false)) return false;
    std::vector<SQInteger> doneJumps;

    // Outer loop header.
    SQInteger outerTop = buf.size;
    if(!loadSlot(0, counterSlot) || !loadSlot(1, boundSlot)) return false;
    if(!emitBytes({0x48, 0x39, 0xc8})) return false; // cmp rax, rcx
    if(!emitJcc(0x8d, doneJumps)) return false;      // jge done

    // Save start-of-iteration outer state & clear didMutate if runtime checks can fail.
    if(hasSideExit) {
        // mov byte [r15 + offsetof(ExecCtx, didMutate)], 0
        if(!emitBytes({0x41, 0xc6, 0x87}) || !emitI32((int32_t)offsetof(ExecCtx, didMutate)) || !byte(0))
            return false;
        if(!loadSlot(0, counterSlot)) return false;
        if(!emitBytes({0x49, 0x89, 0x87}) || !emitI32((int32_t)offsetof(ExecCtx, savedCounter))) return false;
        for(size_t k = 0; k < carrySlots.size() && k < MaxCarry; ++k) {
            if(!loadSlot(0, carrySlots[k])) return false;
            if(!emitBytes({0x49, 0x89, 0x87}) ||
               !emitI32((int32_t)(offsetof(ExecCtx, savedCarry) + k * 8))) return false;
        }
    }

    // Recursive unit emitter (inlines child units at each call site).
    std::function<bool(int, int, std::vector<SQInteger> &)> emitUnit;
    emitUnit = [&](int uid, int retDestSlot, std::vector<SQInteger> &retJumps) -> bool {
        const Unit &u = units[uid];
        const SQFunctionProto *p = u.proto;
        const int base = u.baseSlot;
        const int ibase = ownedMode ? u.instBaseSlot : u.baseSlot;
        const int nins = (int)p->_ninstructions;
        const auto &slotOwnedInst = unitOwnedInst[uid];

        auto isOwnedSl = [&](int sl) -> bool {
            return ownedMode && sl >= 0 && sl < (int)slotOwnedInst.size() && slotOwnedInst[sl];
        };
        auto fslotOf = [&](int sl, const GType &t) -> int {
            // A null check can refine an instance without moving its value.
            // The scalar slot may still contain an earlier integer.
            return isOwnedSl(sl) && (t.kind == GT_INST || t.kind == GT_NULL) ? ibase + sl : base + sl;
        };
        auto fslotInst = [&](int sl) -> int { return ibase + sl; };

        // Compute predecessor count per PC inside [u.first, u.last] for sound peepholes.
        std::vector<int> predCount(nins + 1, 0);
        predCount[u.first] = 1;
        for(int pc = u.first; pc < u.last; ++pc) {
            if(!u.reachable[pc]) continue;
            const auto &ins = p->_instructions[pc];
            if(ins.op == _OP_JMP) {
                int tgt = pc + 1 + ins._arg1;
                if(tgt >= u.first && tgt <= u.last) predCount[tgt]++;
            } else if(ins.op == _OP_JZ || ins.op == _OP_JCMP) {
                int tgt = pc + 1 + ins._arg1;
                if(pc + 1 <= u.last) predCount[pc + 1]++;
                if(tgt >= u.first && tgt <= u.last) predCount[tgt]++;
            } else if(ins.op != _OP_RETURN && ins.op != _OP_TAILCALL) {
                if(pc + 1 <= u.last) predCount[pc + 1]++;
            }
        }

        // Zero out any non-arg owned inst slots at unit entry so old pointers aren't released.
        if(ownedMode) {
            for(int sl = 0; sl < p->_stacksize; ++sl) {
                if(!isOwnedSl(sl)) continue;
                if(uid > 0 && sl < (int)u.entryArgs.size() && u.entryArgs[sl].kind == GT_INST) continue;
                if(!storeSlotImm(fslotInst(sl), 0)) return false;
            }
        }

        std::vector<SQInteger> pcOffset(nins + 1, -1);
        std::map<int, std::vector<SQInteger>> fwdJumps;
        // Track EXISTS -> GET hash probe reuse PCs.
        std::vector<bool> reuseTableGet(nins + 1, false);

        auto jumpToPc = [&](int tgt, bool isCond, unsigned char cc) -> bool {
            if(pcOffset[tgt] >= 0) {
                if(isCond) {
                    if(!emitBytes({0x0f, cc})) return false;
                } else {
                    if(!byte(0xe9)) return false;
                }
                return emitI32((int32_t)(pcOffset[tgt] - buf.size - 4));
            }
            return isCond ? emitJcc(cc, fwdJumps[tgt]) : emitJmp(fwdJumps[tgt]);
        };

        auto emitCalleeCleanup = [&](int keepSlot) -> bool {
            if(!ownedMode) return true;
            for(int sl = 0; sl < p->_stacksize; ++sl) {
                if(!isOwnedSl(sl) || sl == keepSlot) continue;
                if(!loadSlot(0, fslotInst(sl))) return false;
                if(!emitBytes({0x31, 0xc9}) || !storeSlot(fslotInst(sl), 1)) return false;
                if(!emitDecRefRax()) return false;
            }
            return true;
        };

        auto getLiteralInt = [&](int idx) -> int64_t {
            const SQObjectPtr &x = p->_literals[idx];
            if(sq_type(x) == OT_INTEGER) return _integer(x);
            if(sq_type(x) == OT_BOOL) return _integer(x) != 0 ? 1 : 0;
            return 0;
        };

        auto fieldOffset = [&](SQClass *cls, SQString *keyStr, int &outIdx) -> int32_t {
            SQObjectPtr ko(keyStr);
            const SQObjectPtr *m = cls->_members->GetRawSlot(ko);
            outIdx = (int)_member_idx(*m);
            return (int32_t)(offsetof(SQInstance, _values) + outIdx * sizeof(SQObjectPtr));
        };

        // Check whether an immediate found successor `foundPc` of EXISTS immediately performs GET
        // on the same (table, key) with no other incoming edges (skipping pure _OP_LINE).
        auto checkExistsReuse = [&](int pc, int foundPc, int tblSlot, int keySlot) -> bool {
            while(foundPc < u.last && u.reachable[foundPc] && predCount[foundPc] == 1 &&
                  p->_instructions[foundPc].op == _OP_LINE)
                ++foundPc;
            if(foundPc < u.first || foundPc >= u.last || !u.reachable[foundPc] || predCount[foundPc] != 1)
                return false;
            const auto &fi = p->_instructions[foundPc];
            if(fi.op == _OP_GET && fi._arg1 == tblSlot && fi._arg2 == keySlot &&
               u.inState[foundPc][tblSlot].kind == GT_TABLE) {
                reuseTableGet[foundPc] = true;
                return true;
            }
            // A fresh load of the same table field is equivalent only
            // if every incoming path used the same receiver and key.
            if(pc == u.first || predCount[pc] != 1 || u.analysis.leaders[pc]) return false;
            const auto &src = p->_instructions[pc - 1];
            if(src.op == _OP_GETK && src._arg0 == tblSlot && src._arg2 != tblSlot &&
               fi.op == _OP_GETK && fi._arg2 == src._arg2 && fi._arg1 == src._arg1 &&
               fi._arg0 != keySlot && foundPc + 1 < u.last && predCount[foundPc + 1] == 1) {
                int nextPc = foundPc + 1;
                while(nextPc < u.last && u.reachable[nextPc] && predCount[nextPc] == 1 &&
                      p->_instructions[nextPc].op == _OP_LINE)
                    ++nextPc;
                if(nextPc < u.last && predCount[nextPc] == 1) {
                    const auto &fi2 = p->_instructions[nextPc];
                    if(fi2.op == _OP_GET && fi2._arg1 == fi._arg0 && fi2._arg2 == keySlot &&
                       u.inState[nextPc][fi._arg0].kind == GT_TABLE) {
                        reuseTableGet[nextPc] = true;
                        return true;
                    }
                }
            }
            return false;
        };

        // When both successors only read fields of the same proven
        // receiver, the two loads can share an address calculation.
        // MOV preserves the flags from the preceding comparison.
        auto canSelect = [&](int branch) {
            if(needCalls || branch + 3 >= u.last || p->_instructions[branch]._arg1 != 2)
                return false;
            for(int pc = branch + 1; pc <= branch + 3; ++pc)
                if(!u.reachable[pc] || predCount[pc] != 1 || fwdJumps.count(pc)) return false;
            const auto &yes = p->_instructions[branch + 1];
            const auto &skip = p->_instructions[branch + 2];
            const auto &no = p->_instructions[branch + 3];
            if(yes.op != _OP_GETK || no.op != _OP_GETK || skip.op != _OP_JMP || skip._arg1 != 1 ||
               yes._arg0 != no._arg0 || yes._arg2 != no._arg2) return false;
            auto &recv = u.inState[branch][yes._arg2];
            if(recv.kind != GT_INST || recv.nullable) return false;
            for(auto key : {yes._arg1, no._arg1}) {
                const auto *m = recv.cls->_members->GetRawSlot(p->_literals[key]);
                // The fused loads read instance memory. A promoted field
                // only has its current value in the assigned XMM register.
                if(!m || !_isfield(*m) || fields.count((int)_member_idx(*m))) return false;
            }
            return true;
        };
        auto selectFields = [&](int branch, unsigned char falseCc) {
            const auto &yes = p->_instructions[branch + 1];
            const auto &no = p->_instructions[branch + 3];
            auto *cls = u.inState[branch][yes._arg2].cls;
            int index;
            int32_t lhs = fieldOffset(cls, _string(p->_literals[yes._arg1]), index);
            int32_t rhs = fieldOffset(cls, _string(p->_literals[no._arg1]), index);
            // cmovcc rax, [rdx + rhs] uses the corresponding Jcc condition.
            unsigned char cmov = 0x40 | (falseCc & 15);
            return loadSlot(2, base + yes._arg2) &&
                   emitBytes({0x48, 0x8b, 0x82}) && emitI32(lhs + 8) &&
                   emitBytes({0x48, 0x0f, cmov, 0x82}) && emitI32(rhs + 8) &&
                   storeSlot(base + yes._arg0, 0);
        };

        // Keep integer peepholes away from mixed operations, even when
        // the previous bytecode supplied an integer constant.
        auto floating = [&](int pc) {
            const auto &ins = p->_instructions[pc];
            const auto &st = u.inState[pc];
            switch(ins.op) {
            case _OP_EQ: case _OP_NE:
                if(ins._arg3) return st[ins._arg2].kind == GT_FLOAT ||
                                     sq_type(p->_literals[ins._arg1]) == OT_FLOAT;
                // Fall through to register operands.
            case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_CMP:
                return st[ins._arg2].kind == GT_FLOAT || st[ins._arg1].kind == GT_FLOAT;
            case _OP_JCMP:
                return st[ins._arg2].kind == GT_FLOAT || st[ins._arg0].kind == GT_FLOAT;
            case _OP_NEG: case _OP_NOT:
                return st[ins._arg1].kind == GT_FLOAT;
            case _OP_JZ:
                return st[ins._arg0].kind == GT_FLOAT;
            default:
                return false;
            }
        };
        auto arithmetic = [](int op) {
            return op == _OP_ADD ? 0x58 : op == _OP_SUB ? 0x5c :
                   op == _OP_MUL ? 0x59 : op == _OP_DIV ? 0x5e : 0;
        };
        auto loadLiteral = [&](int dst, int index) {
            const auto &value = p->_literals[index];
            if(sq_type(value) == OT_FLOAT) {
                int reg = xmm[base + dst];
                if(reg >= 0) return fpLiteral(reg, _float(value));
                return fpLiteral(0, _float(value)) && storeFp(base + dst, 0);
            }
            if(sq_type(value) == OT_STRING) return true;
            if(!storeSlotImm(base + dst, getLiteralInt(index))) return false;
            if(isOwnedSl(dst) && sq_type(value) == OT_NULL)
                return emitBytes({0x31, 0xc0}) && storeOwnedSlotFromRax(fslotInst(dst), true);
            return true;
        };

        for(int pc = u.first; pc < u.last; ++pc) {
            pcOffset[pc] = buf.size;
            auto fIt = fwdJumps.find(pc);
            if(fIt != fwdJumps.end()) {
                if(!patchList(fIt->second, pcOffset[pc])) return false;
                fwdJumps.erase(fIt);
            }
            if(!u.reachable[pc]) continue;

            const auto &ins = p->_instructions[pc];
            const int op = ins.op, d = ins._arg0, a = ins._arg1, b = ins._arg2, c = ins._arg3;
            const auto &st = u.inState[pc];
            // MAXSD(-x, x) selects x for equal zeros and NaNs. This
            // preserves the exact bits required by "if (x < 0.0) x = -x".
            if(!needCalls && op == _OP_LOAD && pc + 2 < u.last &&
               sq_type(p->_literals[a]) == OT_FLOAT && _float(p->_literals[a]) == 0.0 &&
               predCount[pc+1] == 1 && predCount[pc+2] == 1 &&
               !fwdJumps.count(pc+1) && !fwdJumps.count(pc+2)) {
                const auto &cmp = p->_instructions[pc+1], &neg = p->_instructions[pc+2];
                const int src = cmp._arg2;
                if(cmp.op == _OP_JCMP && cmp._arg3 == CMP_L && cmp._arg1 == 1 &&
                   cmp._arg0 == d && src != d && st[src].kind == GT_FLOAT &&
                   neg.op == _OP_NEG && neg._arg0 == src && neg._arg1 == src &&
                   (pc+3 >= nins || !u.analysis.live_in[pc+3].test(d))) {
                    const int reg = fpSource(base + src, 1);
                    if(reg < 0 || !fpLiteral(0, -0.0) || !fpOp(0x57, 0, reg, 0x66) ||
                       !fpOp(0x5f, 0, reg) || !storeFp(base + src, 0)) return false;
                    pc += 2;
                    continue;
                }
            }
            if(floating(pc)) {
                if(int opcode = arithmetic(op)) {
                    // Arithmetic overwrites the left input. Only write
                    // directly into a destination that cannot alias rhs.
                    int out = xmm[base + d];
                    if(out < 0 || d == a) out = 0;
                    if(!number(out, base + b, st[b].kind)) return false;
                    int rhs = xmm[base + a];
                    if(rhs < 0 || st[a].kind != GT_FLOAT) {
                        if(!number(1, base + a, st[a].kind)) return false;
                        rhs = 1;
                    }
                    if(!fpOp(opcode, out, rhs) || !storeFp(base + d, out)) return false;
                } else if(op == _OP_NEG) {
                    if(!loadSlot(0, base + a) || !emitBytes({0x48, 0x0f, 0xba, 0xf8, 63}) ||
                       !storeSlot(base + d, 0)) return false;
                } else if(op == _OP_NOT || op == _OP_JZ) {
                    // Shifting out the sign tests both representations of zero.
                    if(!loadSlot(0, base + (op == _OP_NOT ? a : d)) ||
                       !emitBytes({0x48, 0x01, 0xc0})) return false;
                    if(op == _OP_JZ) {
                        if(!jumpToPc(pc + 1 + a, true, 0x84)) return false;
                    } else if(!emitBytes({0x0f, 0x94, 0xc0, 0x0f, 0xb6, 0xc0}) ||
                              !storeSlot(base + d, 0)) return false;
                } else {
                    int rhs = op == _OP_JCMP ? d : a;
                    if(op == _OP_EQ || op == _OP_NE) {
                        if(!number(0, base + b, st[b].kind)) return false;
                        if(c) {
                            if(!fpLiteral(1, tofloat(p->_literals[a]))) return false;
                        } else if(!number(1, base + rhs, st[rhs].kind)) return false;
                        if(!floatEqual(op == _OP_EQ)) return false;
                    } else {
                        // A conditional copy between the two compared doubles
                        // can use MINSD/MAXSD. The second operand wins ties
                        // and unordered comparisons. ObjCmp orders distinct
                        // zeros and NaNs as greater, so place the chosen
                        // operand on that side for each comparison direction.
                        if(op == _OP_JCMP && a == 1 && pc+1 < u.last &&
                           st[b].kind == GT_FLOAT && st[rhs].kind == GT_FLOAT &&
                           predCount[pc+1] == 1 && !fwdJumps.count(pc+1)) {
                            const auto &mv = p->_instructions[pc+1];
                            if(mv.op == _OP_MOVE && ((mv._arg0 == b && mv._arg1 == rhs) ||
                                                     (mv._arg0 == rhs && mv._arg1 == b))) {
                                const int dst = base + mv._arg0, src = base + mv._arg1;
                                const bool greater = c == CMP_G || c == CMP_GE;
                                const int opcode = (mv._arg0 == rhs) == greater ? 0x5f : 0x5d;
                                const int in = fpSource(greater ? src : dst, 1);
                                const int out = greater && xmm[dst] >= 0 ? xmm[dst] : 0;
                                if(in < 0 || (out == 0 && !loadFp(0, greater ? dst : src)) ||
                                   !fpOp(opcode, out, in) || !storeFp(dst, out)) return false;
                                ++pc;
                                continue;
                            }
                        }
                        auto operand = [&](int sl, int scratch) {
                            int reg = xmm[base + sl];
                            if(reg >= 0 && st[sl].kind == GT_FLOAT) return reg;
                            return number(scratch, base + sl, st[sl].kind) ? scratch : -1;
                        };
                        int left = operand(b, 0), right = operand(rhs, 1);
                        if(left < 0 || right < 0) return false;
                        const bool bothFloat = st[b].kind == GT_FLOAT && st[rhs].kind == GT_FLOAT;
                        if(op == _OP_JCMP) {
                            if(a == 2 && pc + 3 < u.last && predCount[pc + 1] == 1 &&
                               predCount[pc + 2] == 1 && predCount[pc + 3] == 1) {
                                const auto &yes = p->_instructions[pc + 1], &skip = p->_instructions[pc + 2];
                                const auto &no = p->_instructions[pc + 3];
                                if(yes.op == _OP_LOAD && skip.op == _OP_JMP && skip._arg1 == 1 &&
                                   no.op == _OP_LOAD && yes._arg0 == no._arg0 &&
                                   sq_type(p->_literals[yes._arg1]) == OT_FLOAT &&
                                   sq_type(p->_literals[no._arg1]) == OT_FLOAT) {
                                    SQInteger y = floatBits(_float(p->_literals[yes._arg1]));
                                    SQInteger n = floatBits(_float(p->_literals[no._arg1]));
                                    if(bothFloat && (c == CMP_L || c == CMP_GE ||
                                                     (left >= 2 && sqjit_native_has_sse41()))) {
                                        if(!selectDoubles(c, left, right, y, n, base + yes._arg0)) return false;
                                    } else {
                                        int cc = floatCompare(c, bothFloat, left, right);
                                        unsigned char cmov = 0x40 | (cc & 15);
                                        if(!cc || !emitBytes({0x48, 0xb8}) || !emitI64(y) ||
                                           !emitBytes({0x48, 0xb9}) || !emitI64(n) ||
                                           !emitBytes({0x48, 0x0f, cmov, 0xc1}) ||
                                           !storeSlot(base + yes._arg0, 0)) return false;
                                    }
                                    pc += 3;
                                    continue;
                                }
                            }
                        }
                        int cc = floatCompare(c, bothFloat, left, right);
                        if(!cc) return false;
                        if(op == _OP_JCMP) {
                            if(!jumpToPc(pc + 1 + a, true, cc)) return false;
                            continue;
                        }
                        unsigned char setTrue = 0x90 | ((cc & 15) ^ 1);
                        if(!emitBytes({0x0f, setTrue, 0xc0})) return false;
                    }
                    if(!emitBytes({0x0f, 0xb6, 0xc0}) || !storeSlot(base + d, 0)) return false;
                }
                continue;
            }

            // Test the input directly when both the zero/null constant
            // and the comparison disappear on both edges. Owned slots
            // still need their usual release when overwritten with null.
            const auto &load = p->_instructions[pc];
            if(!needCalls && pc + 2 < u.last && predCount[pc + 1] == 1 && predCount[pc + 2] == 1 &&
               !floating(pc + 1) &&
               ((load.op == _OP_LOADNULLS && load._arg1 == 1) ||
                (load.op == _OP_LOADINT && load._arg1 == 0))) {
                const auto &cmp = p->_instructions[pc + 1];
                const auto &jump = p->_instructions[pc + 2];
                if((cmp.op == _OP_EQ || cmp.op == _OP_NE) && !cmp._arg3 &&
                   cmp._arg1 == load._arg0 && cmp._arg2 != load._arg0 &&
                   jump.op == _OP_JZ && jump._arg0 == cmp._arg0) {
                    const int target = pc + 3 + jump._arg1;
                    auto dead = [&](int dest) {
                        return dest == nins || (!u.analysis.live_in[dest].test(cmp._arg0) &&
                                                !u.analysis.live_in[dest].test(load._arg0));
                    };
                    if(target >= u.first && target <= u.last && dead(target) && dead(pc + 3)) {
                        if(!loadSlot(0, base + cmp._arg2) || !emitBytes({0x48, 0x85, 0xc0})) return false;
                        const unsigned char cc = cmp.op == _OP_EQ ? 0x85 : 0x84;
                        if(canSelect(pc + 2)) {
                            if(!selectFields(pc + 2, cc)) return false;
                            pc += 5;
                        } else {
                            if(!jumpToPc(target, true, cc)) return false;
                            pc += 2;
                        }
                        continue;
                    }
                }
            }

            // Fold an immediate integer into the following operation.
            if(pc + 1 < u.last && predCount[pc + 1] == 1 && !fwdJumps.count(pc + 1)) {
                const auto &i0 = p->_instructions[pc];
                const auto &next = p->_instructions[pc + 1];
                if(i0.op == _OP_LOAD && sq_type(p->_literals[i0._arg1]) == OT_FLOAT &&
                   arithmetic(next.op) && next._arg1 == i0._arg0 && next._arg2 != i0._arg0 &&
                   (next._arg0 == i0._arg0 || pc + 2 >= nins || !u.analysis.live_in[pc + 2].test(i0._arg0))) {
                    int dst = base + next._arg0;
                    int out = xmm[dst] >= 0 ? xmm[dst] : 0;
                    if(!number(out, base + next._arg2, st[next._arg2].kind) ||
                       !fpLiteral(out, _float(p->_literals[i0._arg1]), arithmetic(next.op)) ||
                       !storeFp(dst, out)) return false;
                    ++pc;
                    continue;
                }
                bool hasImm = false;
                int64_t immVal = 0;
                if(i0.op == _OP_LOADINT) {
                    hasImm = true;
                    immVal = (int64_t)i0._arg1;
                } else if(i0.op == _OP_LOAD && sq_type(p->_literals[i0._arg1]) == OT_INTEGER) {
                    int64_t v = _integer(p->_literals[i0._arg1]);
                    if(v >= INT32_MIN && v <= INT32_MAX) { hasImm = true; immVal = v; }
                }
                if(hasImm && !floating(pc + 1)) {
                    const int csl = i0._arg0;
                    const auto &i1 = p->_instructions[pc + 1];
                    const bool deadAfter = (pc + 2 >= nins || !u.analysis.live_in[pc + 2].test(csl));
                    // The right operand is a and the left operand is b.
                    if(i1.op == _OP_ADD || i1.op == _OP_SUB || i1.op == _OP_MUL || i1.op == _OP_BITW) {
                        const bool comm = (i1.op == _OP_ADD || i1.op == _OP_MUL ||
                                           (i1.op == _OP_BITW && (i1._arg3 == BW_AND || i1._arg3 == BW_OR ||
                                                                  i1._arg3 == BW_XOR)));
                        int lhsSlot = -1;
                        if(i1._arg1 == csl && i1._arg2 != csl && (deadAfter || i1._arg0 == csl))
                            lhsSlot = i1._arg2;
                        else if(comm && i1._arg2 == csl && i1._arg1 != csl && (deadAfter || i1._arg0 == csl))
                            lhsSlot = i1._arg1;
                        if(lhsSlot >= 0) {
                            if(!loadSlot(0, base + lhsSlot)) return false;
                            if(!emitAluImm(i1.op, i1._arg3, immVal)) return false;
                            if(!storeSlot(base + i1._arg0, 0)) return false;
                            pc += 1;
                            continue;
                        }
                    }
                    // JCMP branches when the comparison of b and d fails.
                    if(i1.op == _OP_JCMP && i1._arg0 == csl && i1._arg2 != csl) {
                        int tgt = pc + 2 + i1._arg1;
                        if(tgt >= u.first && tgt <= u.last && deadAfter &&
                           (tgt >= nins || !u.analysis.live_in[tgt].test(csl))) {
                            if(!loadSlot(0, base + i1._arg2) || !emitCmpImm(immVal)) return false;
                            unsigned char falseCc = i1._arg3 == CMP_L ? 0x8d : i1._arg3 == CMP_LE ? 0x8f
                                                  : i1._arg3 == CMP_G ? 0x8e : 0x8c;
                            if(!jumpToPc(tgt, true, falseCc)) return false;
                            pc += 1;
                            continue;
                        }
                    }
                    // CMP stores the comparison result in d.
                    if(i1.op == _OP_CMP && i1._arg1 == csl && i1._arg2 != csl && (deadAfter || i1._arg0 == csl)) {
                        if(!loadSlot(0, base + i1._arg2) || !emitCmpImm(immVal)) return false;
                        unsigned char setcc = i1._arg3 == CMP_L ? 0x9c : i1._arg3 == CMP_LE ? 0x9e
                                            : i1._arg3 == CMP_G ? 0x9f : 0x9d;
                        if(!emitBytes({0x0f, setcc, 0xc0, 0x0f, 0xb6, 0xc0})) return false;
                        if(!storeSlot(base + i1._arg0, 0)) return false;
                        pc += 1;
                        continue;
                    }
                }
            }

            // Branch on flags when neither successor uses the boolean result.
            if(pc + 1 < u.last && predCount[pc + 1] == 1 && !fwdJumps.count(pc + 1)) {
                const auto &i0 = p->_instructions[pc];
                const auto &i1 = p->_instructions[pc + 1];
                if((i0.op == _OP_EQ || i0.op == _OP_NE || i0.op == _OP_CMP) &&
                   i1.op == _OP_JZ && i1._arg0 == i0._arg0) {
                    int tgt = pc + 2 + i1._arg1;
                    if(tgt >= u.first && tgt <= u.last &&
                       (pc + 2 >= nins || !u.analysis.live_in[pc + 2].test(i0._arg0)) &&
                       (tgt >= nins || !u.analysis.live_in[tgt].test(i0._arg0))) {
                        const auto &st0 = u.inState[pc];
                        if(!loadSlot(0, fslotOf(i0._arg2, st0[i0._arg2]))) return false;
                        if((i0.op == _OP_EQ || i0.op == _OP_NE) && i0._arg3) {
                            if(!emitCmpImm(getLiteralInt(i0._arg1))) return false;
                        } else {
                            if(!loadSlot(1, fslotOf(i0._arg1, st0[i0._arg1])) || !emitBytes({0x48, 0x39, 0xc8}))
                                return false;
                        }
                        unsigned char cc = 0x85;
                        if(i0.op == _OP_EQ) cc = 0x85;
                        else if(i0.op == _OP_NE) cc = 0x84;
                        else cc = i0._arg3 == CMP_L ? 0x8d : i0._arg3 == CMP_LE ? 0x8f
                                : i0._arg3 == CMP_G ? 0x8e : 0x8c;
                        if(canSelect(pc + 1)) {
                            if(!selectFields(pc + 1, cc)) return false;
                            pc += 4;
                            continue;
                        }
                        if(!jumpToPc(tgt, true, cc)) return false;
                        pc += 1;
                        continue;
                    }
                }
                // Positive membership falls through to the hit path.
                if(i0.op == _OP_EXISTS && i1.op == _OP_JZ && i1._arg0 == i0._arg0) {
                    int tgt = pc + 2 + i1._arg1;
                    if(tgt >= u.first && tgt <= u.last &&
                       (pc + 2 >= nins || !u.analysis.live_in[pc + 2].test(i0._arg0)) &&
                       (tgt >= nins || !u.analysis.live_in[tgt].test(i0._arg0))) {
                        if(!loadSlot(0, base + i0._arg1) || !loadSlot(1, base + i0._arg2)) return false;
                        if(!emitInlineTableGet()) return false;
                        if(checkExistsReuse(pc, pc + 2, i0._arg1, i0._arg2)) {
                            if(!emitBytes({0x49, 0x89, 0x87}) || !emitI32((int32_t)offsetof(ExecCtx, cachedVal)))
                                return false;
                        }
                        if(!emitBytes({0x48, 0x85, 0xc0})) return false;
                        if(!jumpToPc(tgt, true, 0x84)) return false; // jz tgt (not found)
                        pc += 1;
                        continue;
                    }
                }
                // The negated membership test branches to the hit path.
                if(pc + 2 < u.last && predCount[pc + 2] == 1 && !fwdJumps.count(pc + 2)) {
                    const auto &i2 = p->_instructions[pc + 2];
                    if(i0.op == _OP_EXISTS && i1.op == _OP_NOT && i1._arg1 == i0._arg0 &&
                       i2.op == _OP_JZ && i2._arg0 == i1._arg0) {
                        int tgt = pc + 3 + i2._arg1;
                        if(tgt >= u.first && tgt <= u.last &&
                           (pc + 3 >= nins || (!u.analysis.live_in[pc + 3].test(i0._arg0) &&
                                               !u.analysis.live_in[pc + 3].test(i1._arg0))) &&
                           (tgt >= nins || (!u.analysis.live_in[tgt].test(i0._arg0) &&
                                            !u.analysis.live_in[tgt].test(i1._arg0)))) {
                            if(!loadSlot(0, base + i0._arg1) || !loadSlot(1, base + i0._arg2)) return false;
                            if(!emitInlineTableGet()) return false;
                            if(checkExistsReuse(pc, tgt, i0._arg1, i0._arg2)) {
                                if(!emitBytes({0x49, 0x89, 0x87}) || !emitI32((int32_t)offsetof(ExecCtx, cachedVal)))
                                    return false;
                            }
                            if(!emitBytes({0x48, 0x85, 0xc0})) return false;
                            if(!jumpToPc(tgt, true, 0x85)) return false; // jnz tgt (found)
                            pc += 2;
                            continue;
                        }
                    }
                }
            }

            const auto &branch = p->_instructions[pc];
            if(branch.op == _OP_JCMP && canSelect(pc)) {
                unsigned char cc = branch._arg3 == CMP_L ? 0x8d : branch._arg3 == CMP_LE ? 0x8f
                                 : branch._arg3 == CMP_G ? 0x8e : 0x8c;
                if(!loadSlot(0, base + branch._arg2) || !loadSlot(1, base + branch._arg0) ||
                   !emitBytes({0x48, 0x39, 0xc8}) || !selectFields(pc, cc)) return false;
                pc += 3;
                continue;
            }

            switch(op) {
            case _OP_LINE: break;
            case _OP_LOADINT:
                if(!storeSlotImm(base + d, a)) return false;
                break;
            case _OP_LOADBOOL:
                if(!storeSlotImm(base + d, a != 0 ? 1 : 0)) return false;
                break;
            case _OP_LOADNULLS:
                for(int i = 0; i < a; ++i) {
                    if(!storeSlotImm(base + d + i, 0)) return false;
                    if(isOwnedSl(d + i)) {
                        if(!emitBytes({0x31, 0xc0}) || !storeOwnedSlotFromRax(fslotInst(d + i), true)) return false;
                    }
                }
                break;
            case _OP_LOAD:
                if(!loadLiteral(d, a)) return false;
                break;
            case _OP_DLOAD:
                if(!loadLiteral(d, a) || !loadLiteral(b, c)) return false;
                break;
            case _OP_MOVE:
                if(st[a].kind == GT_FLOAT) {
                    if(!copyFloatSlot(base + d, base + a)) return false;
                } else if(st[a].isScalarVal() || st[a].isPtrVal() || st[a].container()) {
                    if(!ownedMode && slotReg[base + d] >= 0) {
                        if(!loadSlot(slotReg[base + d], base + a)) return false;
                        break;
                    }
                    if(!loadSlot(0, fslotOf(a, st[a]))) return false;
                    if(isOwnedSl(d) && st[a].kind == GT_INST) {
                        if(!emitIncRefRax(!st[a].nullable)) return false;
                        if(!storeOwnedSlotFromRax(fslotInst(d), true)) return false;
                    } else if(isOwnedSl(d) && st[a].kind == GT_NULL) {
                        if(!storeSlot(base + d, 0)) return false;
                        if(!emitBytes({0x31, 0xc0}) || !storeOwnedSlotFromRax(fslotInst(d), true)) return false;
                    } else {
                        if(!storeSlot(base + d, 0)) return false;
                    }
                }
                break;
            case _OP_DMOVE: {
                auto doMove = [&](int dst, int src) -> bool {
                    if(st[src].kind == GT_FLOAT) return copyFloatSlot(base + dst, base + src);
                    if(st[src].isScalarVal() || st[src].isPtrVal() || st[src].container()) {
                        if(!loadSlot(0, fslotOf(src, st[src]))) return false;
                        if(isOwnedSl(dst) && st[src].kind == GT_INST) {
                            if(!emitIncRefRax(!st[src].nullable)) return false;
                            return storeOwnedSlotFromRax(fslotInst(dst), true);
                        }
                        if(isOwnedSl(dst) && st[src].kind == GT_NULL) {
                            if(!storeSlot(base + dst, 0)) return false;
                            if(!emitBytes({0x31, 0xc0})) return false;
                            return storeOwnedSlotFromRax(fslotInst(dst), true);
                        }
                        return storeSlot(base + dst, 0);
                    }
                    return true;
                };
                if(!doMove(d, a) || !doMove(b, c)) return false;
                break;
            }
            case _OP_ADD:
            case _OP_SUB:
            case _OP_MUL:
                if(!loadSlot(0, base + b) || !loadSlot(1, base + a)) return false;
                if(op == _OP_ADD) { if(!emitBytes({0x48, 0x01, 0xc8})) return false; }
                else if(op == _OP_SUB) { if(!emitBytes({0x48, 0x29, 0xc8})) return false; }
                else { if(!emitBytes({0x48, 0x0f, 0xaf, 0xc1})) return false; }
                if(!storeSlot(base + d, 0)) return false;
                break;
            case _OP_BITW:
                if(!loadSlot(0, base + b) || !loadSlot(1, base + a)) return false;
                switch(c) {
                case BW_AND: if(!emitBytes({0x48, 0x21, 0xc8})) return false; break;
                case BW_OR:  if(!emitBytes({0x48, 0x09, 0xc8})) return false; break;
                case BW_XOR: if(!emitBytes({0x48, 0x31, 0xc8})) return false; break;
                case BW_SHIFTL: if(!emitBytes({0x48, 0xd3, 0xe0})) return false; break;
                case BW_SHIFTR: if(!emitBytes({0x48, 0xd3, 0xf8})) return false; break;
                case BW_USHIFTR: if(!emitBytes({0x48, 0xd3, 0xe8})) return false; break;
                default: return false;
                }
                if(!storeSlot(base + d, 0)) return false;
                break;
            case _OP_NEG:
                if(!loadSlot(0, base + a) || !emitBytes({0x48, 0xf7, 0xd8}) || !storeSlot(base + d, 0)) return false;
                break;
            case _OP_BWNOT:
                if(!loadSlot(0, base + a) || !emitBytes({0x48, 0xf7, 0xd0}) || !storeSlot(base + d, 0)) return false;
                break;
            case _OP_INCL:
            case _OP_PINCL:
                if(!loadSlot(0, base + a)) return false;
                if(op == _OP_PINCL) { if(!storeSlot(base + d, 0)) return false; }
                if(!emitBytes({0x48, 0x83, 0xc0, (unsigned char)(int8_t)c})) return false;
                if(!storeSlot(base + a, 0)) return false;
                break;
            case _OP_GET:
            case _OP_GETK:
            case _OP_PREPCALL:
            case _OP_PREPCALLK: {
                bool prep = op == _OP_PREPCALLK || op == _OP_PREPCALL;
                bool cached = op == _OP_GETK || op == _OP_PREPCALLK;
                int recvIdx = op == _OP_GET ? a : b;
                GType self = st[recvIdx];
                if(prep && (self.numeric() || self.kind == GT_ARRAY)) {
                    if(!loadSlot(0, base + recvIdx) || !storeSlot(base + c, 0)) return false;
                    break;
                }
                if(self.kind == GT_ARRAY) {
                    if(!loadSlot(0, base + recvIdx)) return false;
                    if(cached) {
                        if(!emitBytes({0x48, 0xb9}) || !emitI64(_integer(p->_literals[a]))) return false;
                    } else if(!loadSlot(1, base + b)) return false;
                    // One unsigned bounds check covers negative indexes. Keep
                    // rcx intact until the error path has taken its copy.
                    SQInteger limit = indexLimit(u, pc);
                    if(limit < 0 || limit >= requiredLength) {
                        if(!emitBytes({0x48, 0x3b, 0x88}) || !emitI32(SQArray::RawSizeOffset()) ||
                           !emitJcc(0x83, errKeyFromRcxJumps)) return false;
                    }
                    if(!emitBytes({0x48, 0x8b, 0x90}) ||
                       !emitI32(SQArray::RawValuesOffset()) ||
                       !emitBytes({0x48, 0xc1, 0xe1, 0x04, 0x48, 0x8b, 0x44, 0x0a, 0x08}) ||
                       !storeSlot(base + d, 0)) return false;
                    break;
                }
                if(self.kind == GT_TABLE && !prep) {
                    if(reuseTableGet[pc]) {
                        ++reuseCount;
                        // Reuse exact non-null value already found by dominating EXISTS.
                        if(!emitBytes({0x49, 0x8b, 0x87}) || !emitI32((int32_t)offsetof(ExecCtx, cachedVal)))
                            return false;
                    } else {
                        if(!loadSlot(0, base + recvIdx)) return false;
                        if(cached) {
                            if(!emitBytes({0x48, 0xb9}) || !emitI64(getLiteralInt(a))) return false;
                        } else if(!loadSlot(1, base + b)) return false;
                        if(!emitInlineTableGet()) return false;
                        // The error handler needs the original key in rcx.
                        if(!emitBytes({0x48, 0x85, 0xc0}) || !emitJcc(0x84, errKeyFromRcxJumps)) return false;
                    }
                    if(isOwnedSl(d)) {
                        if(!emitIncRefRax(true)) return false;
                        if(!storeOwnedSlotFromRax(fslotInst(d), true)) return false;
                    } else {
                        if(!storeSlot(base + d, 0)) return false;
                    }
                    break;
                }
                if(self.kind == GT_BORROWED) break; // Compile-time global class constant via roottable
                SQString *keyStr = cached ? _string(p->_literals[a]) : st[op == _OP_GET ? b : a].key;
                SQObjectPtr ko(keyStr);
                const SQObjectPtr *m = self.cls->_members->GetRawSlot(ko);
                if(!m) break; // Compile-time global class constant
                if(prep) {
                    if(!loadSlot(0, fslotOf(recvIdx, self))) return false;
                    if(self.nullable) {
                        int sid = getErrSite(ERR_NULL_GET, keyStr);
                        if(!emitBytes({0x48, 0x85, 0xc0}) || !emitJcc(0x84, errJumps[sid])) return false;
                    }
                    if(isOwnedSl(c)) {
                        if(!emitIncRefRax(true)) return false;
                        if(!storeOwnedSlotFromRax(fslotInst(c), true)) return false;
                    } else {
                        if(!storeSlot(base + c, 0)) return false;
                    }
                }
                if(_ismethod(*m)) {
                    if(!prep && self.nullable) {
                        int sid = getErrSite(ERR_NULL_GET, keyStr);
                        if(!loadSlot(0, fslotOf(recvIdx, self)) || !emitBytes({0x48, 0x85, 0xc0}) ||
                           !emitJcc(0x84, errJumps[sid])) return false;
                    }
                    break;
                }
                int fidx = (int)_member_idx(*m);
                int32_t foff = (int32_t)(offsetof(SQInstance, _values) + fidx * sizeof(SQObjectPtr));
                const GType &ft = schemas[self.cls].fields[fidx].type;
                if(ft.kind == GT_FLOAT) {
                    auto field = fields.find(fidx);
                    if(field != fields.end()) {
                        if(!storeFp(base + d, field->second)) return false;
                        break;
                    }
                    // The preceding field load still holds the value when
                    // both reads are consecutive and the receiver is intact.
                    if(op == _OP_GETK && pc > u.first && !u.analysis.leaders[pc]) {
                        const auto &prev = p->_instructions[pc - 1];
                        if(prev.op == _OP_GETK && prev._arg2 == b && prev._arg1 == a && prev._arg0 != b) {
                            if(!copyFloatSlot(base + d, base + prev._arg0)) return false;
                            break;
                        }
                    }
                }
                if(!loadSlot(0, fslotOf(recvIdx, self))) return false;
                if(self.nullable) {
                    int sid = getErrSite(ERR_NULL_GET, keyStr);
                    if(!emitBytes({0x48, 0x85, 0xc0}) || !emitJcc(0x84, errJumps[sid])) return false;
                }
                if(ft.kind == GT_FLOAT) {
                    int reg = xmm[base + d] >= 0 ? xmm[base + d] : 0;
                    if(!fpMem(reg, 0, foff + 8, false) || !storeFp(base + d, reg)) return false;
                    break;
                }
                if(!emitBytes({0x48, 0x8b, 0x80}) || !emitI32(foff + 8)) return false;
                if(isOwnedSl(d) && ft.isPtrVal()) {
                    // A null field also replaces the owned value. A later
                    // join reads the instance slot even on the null path.
                    if(ft.kind == GT_INST && !emitIncRefRax(!ft.nullable)) return false;
                    if(!storeOwnedSlotFromRax(fslotInst(d), true)) return false;
                } else {
                    if(!storeSlot(base + d, 0)) return false;
                }
                break;
            }
            case _OP_SET: {
                GType self = st[a], val = st[c];
                int fidx = 0;
                int32_t foff = fieldOffset(self.cls, st[b].key, fidx);
                const GType &ft = schemas[self.cls].fields[fidx].type;
                auto field = fields.find(fidx);
                if(field != fields.end()) {
                    if(!loadFp(field->second, base + c)) return false;
                } else if(ft.kind == GT_INT || ft.kind == GT_FLOAT) {
                    if(!loadSlot(2, fslotOf(a, self))) return false;
                    if(self.nullable) {
                        if(!emitBytes({0x48, 0x85, 0xd2}) || !emitJcc(0x84, getNullSetJumps())) return false;
                    }
                    int fp = ft.kind == GT_FLOAT ? xmm[base + c] : -1;
                    if(fp >= 0) {
                        if(!fpMem(fp, 2, foff + 8, true)) return false;
                    } else if(!loadSlot(0, base + c) || !emitBytes({0x48, 0x89, 0x82}) ||
                              !emitI32(foff + 8)) return false;
                    if(!emitMarkMutated()) return false;
                    // Only forward to a read dominated by that store.
                    if(d == 255 && pc + 1 < u.last && predCount[pc + 1] == 1) {
                        const auto &read = p->_instructions[pc + 1];
                        if(read.op == _OP_GETK && read._arg2 == a &&
                           sq_type(p->_literals[read._arg1]) == OT_STRING &&
                           _string(p->_literals[read._arg1]) == st[b].key) {
                            if(fp >= 0) {
                                if(!storeFp(base + read._arg0, fp)) return false;
                            } else if(!storeSlot(base + read._arg0, 0)) return false;
                            ++pc;
                        }
                    }
                } else {
                    // Validate the destination before acquiring the new owner.
                    if(!loadSlot(2, fslotOf(a, self))) return false;
                    if(self.nullable) {
                        if(!emitBytes({0x48, 0x85, 0xd2}) || !emitJcc(0x84, getNullSetJumps())) return false;
                    }
                    if(val.kind == GT_NULL) {
                        if(!emitBytes({0x31, 0xc0})) return false;
                    } else {
                        if(!loadSlot(0, fslotOf(c, val))) return false;
                        if(ownedMode && !emitIncRefRax(!val.nullable)) return false;
                    }
                    if(ownedMode && (!emitBytes({0x48, 0x8b, 0x8a}) || !emitI32(foff + 8))) return false;
                    if(val.kind == GT_NULL) {
                        if(!emitBytes({0xc7, 0x82}) || !emitI32(foff) || !emitI32((int32_t)OT_NULL)) return false;
                    } else if(!val.nullable) {
                        if(!emitBytes({0xc7, 0x82}) || !emitI32(foff) || !emitI32((int32_t)OT_INSTANCE)) return false;
                    } else {
                        if(!emitBytes({0x41, 0xb8}) || !emitI32((int32_t)OT_NULL)) return false;
                        if(!emitBytes({0x41, 0xb9}) || !emitI32((int32_t)OT_INSTANCE)) return false;
                        if(!emitBytes({0x48, 0x85, 0xc0, 0x45, 0x0f, 0x45, 0xc1})) return false;
                        if(!emitBytes({0x44, 0x89, 0x82}) || !emitI32(foff)) return false;
                    }
                    if(!emitBytes({0x48, 0x89, 0x82}) || !emitI32(foff + 8)) return false;
                    if(!emitMarkMutated()) return false;
                    if(ownedMode && (!emitBytes({0x48, 0x89, 0xc8}) || !emitDecRefRax())) return false;
                }
                if(d != 255) {
                    if(val.kind == GT_NULL) {
                        if(!storeSlotImm(base + d, 0)) return false;
                        if(isOwnedSl(d)) {
                            if(!emitBytes({0x31, 0xc0}) || !storeOwnedSlotFromRax(fslotInst(d), true)) return false;
                        }
                    } else if(isOwnedSl(d) && val.kind == GT_INST) {
                        if(!loadSlot(0, fslotOf(c, val))) return false;
                        if(!emitIncRefRax(!val.nullable)) return false;
                        if(!storeOwnedSlotFromRax(fslotInst(d), true)) return false;
                    } else {
                        if(!loadSlot(0, fslotOf(c, val)) || !storeSlot(base + d, 0)) return false;
                    }
                }
                break;
            }
            case _OP_EXISTS:
                if(!loadSlot(0, base + a) || !loadSlot(1, base + b)) return false;
                if(!emitInlineTableGet()) return false;
                if(!emitBytes({0x48, 0x85, 0xc0, 0x0f, 0x95, 0xc0, 0x0f, 0xb6, 0xc0})) return false;
                if(!storeSlot(base + d, 0)) return false;
                break;
            case _OP_NEWSLOT:
                if(SQJIT_ABI_WIN64) {
                    if(!loadSlot(1, base + a) || !loadSlot(2, base + b) || !loadSlot(8, fslotOf(c, st[c]))) return false;
                } else {
                    if(!loadSlot(7, base + a) || !loadSlot(6, base + b) || !loadSlot(2, fslotOf(c, st[c]))) return false;
                }
                if(!emitCallHelper((uintptr_t)gl_table_newslot_int)) return false;
                if(!emitMarkMutated()) return false;
                if(d != 255) {
                    if(!loadSlot(0, fslotOf(c, st[c]))) return false;
                    if(isOwnedSl(d)) {
                        if(!emitIncRefRax(true)) return false;
                        if(!storeOwnedSlotFromRax(fslotInst(d), true)) return false;
                    } else {
                        if(!storeSlot(base + d, 0)) return false;
                    }
                }
                break;
            case _OP_DELETE: {
                const bool deadRes = (d == 255) || (pc + 1 < nins && !u.analysis.live_in[pc + 1].test(d));
                // Save key into ctx->errKey before helper call so missing-key failure reports exact key.
                if(!loadSlot(0, base + b)) return false;
                if(!emitBytes({0x49, 0x89, 0x87}) || !emitI32((int32_t)offsetof(ExecCtx, errKey))) return false;
                if(SQJIT_ABI_WIN64) {
                    if(!loadSlot(1, base + a) || !loadSlot(2, base + b)) return false;
                } else {
                    if(!loadSlot(7, base + a) || !loadSlot(6, base + b)) return false;
                }
                if(!emitCallHelper((uintptr_t)(deadRes ? (void *)gl_table_remove_int_void
                                                       : (void *)gl_table_delete_int)))
                    return false;
                if(!emitBytes({0x48, 0x85, 0xc0}) || !emitJcc(0x84, getIntKeyJumps())) return false;
                if(!emitMarkMutated()) return false;
                if(!deadRes) {
                    if(isOwnedSl(d)) {
                        if(!storeOwnedSlotFromRax(fslotInst(d), true)) return false;
                    } else {
                        if(!storeSlot(base + d, 0)) return false;
                    }
                }
                break;
            }
            case _OP_EQ:
            case _OP_NE: {
                if(!loadSlot(0, fslotOf(b, st[b]))) return false;
                if(c) {
                    if(!emitCmpImm(getLiteralInt(a))) return false;
                } else {
                    if(!loadSlot(1, fslotOf(a, st[a])) || !emitBytes({0x48, 0x39, 0xc8})) return false;
                }
                if(!emitBytes({0x0f, (unsigned char)(op == _OP_EQ ? 0x94 : 0x95), 0xc0, 0x0f, 0xb6, 0xc0}))
                    return false;
                if(!storeSlot(base + d, 0)) return false;
                break;
            }
            case _OP_NOT:
                if(!loadSlot(0, fslotOf(a, st[a]))) return false;
                if(!emitBytes({0x48, 0x85, 0xc0, 0x0f, 0x94, 0xc0, 0x0f, 0xb6, 0xc0})) return false;
                if(!storeSlot(base + d, 0)) return false;
                break;
            case _OP_CMP: {
                if(!loadSlot(0, base + b) || !loadSlot(1, base + a) || !emitBytes({0x48, 0x39, 0xc8})) return false;
                unsigned char setcc = c == CMP_L ? 0x9c : c == CMP_LE ? 0x9e : c == CMP_G ? 0x9f : 0x9d;
                if(!emitBytes({0x0f, setcc, 0xc0, 0x0f, 0xb6, 0xc0})) return false;
                if(!storeSlot(base + d, 0)) return false;
                break;
            }
            case _OP_JMP:
                if(!jumpToPc(pc + 1 + a, false, 0)) return false;
                break;
            case _OP_JCMP: {
                if(!loadSlot(0, base + b) || !loadSlot(1, base + d) || !emitBytes({0x48, 0x39, 0xc8})) return false;
                unsigned char falseCc = c == CMP_L ? 0x8d : c == CMP_LE ? 0x8f : c == CMP_G ? 0x8e : 0x8c;
                if(!jumpToPc(pc + 1 + a, true, falseCc)) return false;
                break;
            }
            case _OP_JZ:
                if(!loadSlot(0, fslotOf(d, st[d])) || !emitBytes({0x48, 0x85, 0xc0})) return false;
                if(!jumpToPc(pc + 1 + a, true, 0x84)) return false;
                break;
            case _OP_CALL:
            case _OP_TAILCALL: {
                if(st[a].kind == GT_TOFLOAT || st[a].kind == GT_LENGTH) {
                    int target = op == _OP_TAILCALL ? retDestSlot : (d == 255 ? -1 : base + d);
                    if(target >= 0) {
                        if(st[a].kind == GT_TOFLOAT) {
                            if(!number(0, base + b, st[b].kind) || !storeFp(target, 0)) return false;
                        } else if(!loadSlot(0, base + b) || !emitBytes({0x48, 0x8b, 0x80}) ||
                                  !emitI32(SQArray::RawSizeOffset()) || !storeSlot(target, 0)) return false;
                    }
                    if(op == _OP_TAILCALL && (!emitCalleeCleanup(-1) || !emitJmp(retJumps))) return false;
                    break;
                }
                auto ctIt = u.ctorClass.find(pc);
                if(ctIt != u.ctorClass.end()) {
                    SQClass *cls = ctIt->second;
                    if(SQJIT_ABI_WIN64) { if(!emitBytes({0x48, 0xb9}) || !emitI64((int64_t)cls)) return false; }
                    else                { if(!emitBytes({0x48, 0xbf}) || !emitI64((int64_t)cls)) return false; }
                    if(!emitCallHelper((uintptr_t)gl_create_instance)) return false;
                    int ctorId = u.ctorUnit.at(pc);
                    if(ctorId >= 0) {
                        const Unit &cu = units[ctorId];
                        int cuInstBase = ownedMode ? cu.instBaseSlot : cu.baseSlot;
                        if(d != 255) {
                            if(!emitIncRefRax(true)) return false;
                            if(!storeOwnedSlotFromRax(fslotInst(d), true)) return false;
                            if(!loadSlot(0, fslotInst(d))) return false;
                        }
                        if(!storeSlot(cuInstBase, 0)) return false;
                        for(int k = 1; k < c; ++k) {
                            const GType &at = st[b + k];
                            if(at.isScalarVal() || at.isPtrVal() || at.container()) {
                                if(!loadSlot(0, fslotOf(b + k, at))) return false;
                                if(ownedMode && at.kind == GT_INST) {
                                    if(!emitIncRefRax(!at.nullable)) return false;
                                    if(!storeSlot(cuInstBase + k, 0)) return false;
                                } else {
                                    if(!storeSlot(cu.baseSlot + k, 0)) return false;
                                }
                            }
                        }
                        std::vector<SQInteger> cRets;
                        if(!emitUnit(ctorId, -1, cRets)) return false;
                        if(!patchList(cRets, buf.size)) return false;
                    } else if(d != 255) {
                        if(!storeOwnedSlotFromRax(fslotInst(d), true)) return false;
                    } else {
                        if(!emitDecRefRax()) return false;
                    }
                    break;
                }
                int cid = u.callUnit.at(pc);
                const Unit &cu = units[cid];
                int cuInstBase = ownedMode ? cu.instBaseSlot : cu.baseSlot;
                for(int k = 0; k < c; ++k) {
                    const GType &at = st[b + k];
                    if(argSource[cu.baseSlot + k] == base + b + k) continue;
                    if(at.kind == GT_FLOAT) {
                        if(!copyFloatSlot(cu.baseSlot + k, base + b + k)) return false;
                    } else if(at.isScalarVal() || at.isPtrVal() || at.container()) {
                        if(!loadSlot(0, fslotOf(b + k, at))) return false;
                        if(ownedMode && at.kind == GT_INST) {
                            if(!emitIncRefRax(!at.nullable)) return false;
                            if(!storeSlot(cuInstBase + k, 0)) return false;
                        } else {
                            if(!storeSlot(cu.baseSlot + k, 0)) return false;
                        }
                    }
                }
                if(op == _OP_TAILCALL) {
                    std::vector<SQInteger> cRets;
                    if(!emitUnit(cid, retDestSlot, cRets)) return false;
                    if(!patchList(cRets, buf.size)) return false;
                    if(!emitCalleeCleanup(-1)) return false;
                    if(!emitJmp(retJumps)) return false;
                } else {
                    std::vector<SQInteger> cRets;
                    bool retIsInst = (cu.retType.kind == GT_INST);
                    int targetSlot = d == 255 ? -1 : ((isOwnedSl(d) && retIsInst) ? fslotInst(d) : (base + d));
                    if(d != 255 && isOwnedSl(d) && (retIsInst || cu.retType.kind == GT_NULL)) {
                        if(!loadSlot(0, fslotInst(d))) return false;
                        if(!emitBytes({0x31, 0xc9}) || !storeSlot(fslotInst(d), 1)) return false;
                        if(!emitDecRefRax()) return false;
                    }
                    if(!emitUnit(cid, targetSlot, cRets)) return false;
                    if(!patchList(cRets, buf.size)) return false;
                }
                break;
            }
            case _OP_RETURN: {
                int keepSlot = -1;
                if(retDestSlot >= 0) {
                    if(d == 255) {
                        if(!storeSlotImm(retDestSlot, 0)) return false;
                    } else if(st[a].kind == GT_FLOAT) {
                        if(!copyFloatSlot(retDestSlot, base + a)) return false;
                    } else {
                        if(!loadSlot(0, fslotOf(a, st[a]))) return false;
                        if(isOwnedSl(a) && st[a].kind == GT_INST) {
                            keepSlot = a; // Transfer ownership & clear slot so side-exit cannot double-release.
                            if(!emitBytes({0x31, 0xc9}) || !storeSlot(fslotInst(a), 1)) return false;
                        }
                        if(!storeSlot(retDestSlot, 0)) return false;
                    }
                }
                if(!emitCalleeCleanup(keepSlot)) return false;
                // Trailing compiler-generated returns are often unreachable.
                int next = pc + 1;
                while(next < u.last && !u.reachable[next]) ++next;
                if(next < u.last && !emitJmp(retJumps)) return false;
                break;
            }
            default: return false;
            }
        }
        pcOffset[u.last] = buf.size;
        auto fIt = fwdJumps.find(u.last);
        if(fIt != fwdJumps.end()) {
            if(!patchList(fIt->second, pcOffset[u.last])) return false;
            fwdJumps.erase(fIt);
        }
        // If uid == 0 owns local GT_INST slots, clean them up at the end of every iteration.
        if(uid == 0 && ownedMode) {
            if(!emitCalleeCleanup(-1)) return false;
        }
        return fwdJumps.empty();
    };

    std::vector<SQInteger> dummyRets;
    if(!emitUnit(0, -1, dummyRets)) return false;

    // Backedge to outer loop header.
    if(!byte(0xe9) || !emitI32((int32_t)(outerTop - buf.size - 4))) return false;

    // ---- Normal Exit ----
    SQInteger donePos = buf.size;
    if(!patchList(doneJumps, donePos) || !transferFields(true)) return false;
    if(!emitBytes({0x31, 0xc0})) return false; // xor eax, eax (0 = normal done)

    // Flush pinned outer slots while preserving the return code in eax.
    SQInteger sharedEpilogue = buf.size;
    for(int sl = 0; sl < root->_stacksize; ++sl) {
        if(xmm[sl] >= 0 && !fpMem(xmm[sl], 3, sl * 8, true)) return false;
        if(slotReg[sl] >= 0) {
            int r = slotReg[sl];
            unsigned char rex = 0x48 | ((r >= 8) ? 4 : 0);
            int disp = sl * 8;
            if(disp < 128) {
                if(!emitBytes({rex, 0x89, (unsigned char)(0x43 | ((r & 7) << 3)), (unsigned char)disp})) return false;
            } else {
                if(!emitBytes({rex, 0x89, (unsigned char)(0x83 | ((r & 7) << 3))}) || !emitI32(disp)) return false;
            }
        }
    }
    if(!needCalls) {
        if(!emitBytes({0x5f, 0x5e})) return false;
    } else {
        if(!emitBytes({0x48, 0x83, 0xc4, 0x28})) return false;
    }
    if(!emitBytes({0x41, 0x5f, 0x41, 0x5e, 0x41, 0x5d, 0x41, 0x5c, 0x5b, 0x5d, 0xc3})) return false;

    // ---- Cold Error Stubs ----
    if(!errKeyFromRcxJumps.empty()) {
        if(!patchList(errKeyFromRcxJumps, buf.size)) return false;
        // mov [r15 + offsetof(ExecCtx, errKey)], rcx
        if(!emitBytes({0x49, 0x89, 0x8f}) || !emitI32((int32_t)offsetof(ExecCtx, errKey))) return false;
        int sid = errIntKeySite >= 0 ? errIntKeySite : getErrSite(ERR_INT_KEY, nullptr);
        if(!byte(0xb8) || !emitI32(sid + 1)) return false;
        if(!byte(0xe9) || !emitI32((int32_t)(sharedEpilogue - buf.size - 4))) return false;
    }
    for(size_t i = 0; i < errJumps.size(); ++i) {
        if(errJumps[i].empty()) continue;
        if(!patchList(errJumps[i], buf.size)) return false;
        if(!byte(0xb8) || !emitI32((int32_t)(i + 1))) return false;
        if(!byte(0xe9) || !emitI32((int32_t)(sharedEpilogue - buf.size - 4))) return false;
    }

    // ---- Shared Cold Release Stub ----
    if(!releaseCalls.empty()) {
        SQInteger stubPos = buf.size;
        if(!patchList(releaseCalls, stubPos)) return false;
        // Inside stub: rsp % 16 == 8 (due to call); sub rsp, 40 aligns to 16 + 32B Win64 shadow.
        if(!emitBytes({0x48, 0x83, 0xec, 0x28})) return false;
        if(SQJIT_ABI_WIN64) { if(!emitBytes({0x48, 0x89, 0xc1})) return false; } // mov rcx, rax
        else                { if(!emitBytes({0x48, 0x89, 0xc7})) return false; } // mov rdi, rax
        if(!emitCallHelper((uintptr_t)gl_release_instance)) return false;
        if(!emitBytes({0x48, 0x83, 0xc4, 0x28, 0xc3})) return false;
    }

    if(!masks.empty()) {
        while(buf.size % 16) if(!byte(0)) return false;
        for(auto &entry : masks)
            if(!patchList(entry.second, buf.size) || !emitI64(entry.first) || !emitI64(0)) return false;
    }
    for(auto &entry : constants) {
        if(!patchList(entry.second, buf.size) || !emitI64(entry.first)) return false;
    }
    frame.assign(totalFrameSlots, 0);
    bodyBytes = (int)buf.size;
    return body.Install(buf.Bytes(), buf.size);
}
