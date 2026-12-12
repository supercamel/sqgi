/* x86-64 lowering for unified trace loads, guards, integer/float SSA, and record fields. */
// Scalar SSA locations are 8-byte slots relative to rbx (Trace::cells).
// Object refs live at r12 (Trace::refs), VM call args at r13 (stack), ExecCtx* at r14.
// Calls use the platform C ABI, including 32-byte shadow space on Windows.

enum IntOp : uintptr_t {
    IOP_ADD = 1,
    IOP_SUB,
    IOP_MUL,
    IOP_DIV,
    IOP_MOD,
    IOP_AND,
    IOP_OR,
    IOP_XOR,
    IOP_SHL,
    IOP_SHR,
    IOP_USHR,
    IOP_NEG,
    IOP_BWNOT,
    IOP_ABS,
    IOP_MIN,
    IOP_MAX
};

struct Emitter {
    enum Kind : uint8_t {
        FArith,
        FUnary,
        FCall,
        FCmpGuard,
        I2F,
        IArith,
        IUnary,
        IDivMod,
        ICmpGuard,
        ITruthGuard,
        IEqConst,
        LoadStack,
        LoadField,
        LoadElemConst,
        LoadElemDyn,
        LoadOuterObj,
        LoadOuterVal,
        CheckLength,
        CppInput,
        CheckDistinct
    };
    struct Node {
        Kind kind;
        uintptr_t op;
        int a, b, c, out, expected;
    };

    Trace &trace;
    std::vector<unsigned char> bytes;
    std::vector<size_t> misses;
    std::vector<uint64_t> &cells;
    std::vector<bool> cellConst;
    std::map<uint64_t, int> floatConstants;
    std::map<uint64_t, int> intConstants;
    std::vector<Node> nodes;
    std::map<std::tuple<int, uintptr_t, int, int, int>, int> common;
    std::vector<int> outputs;

    void emit(std::initializer_list<unsigned char> b) { bytes.insert(bytes.end(), b); }
    template <class T> void data(T x)
    {
        auto p = reinterpret_cast<const unsigned char *>(&x);
        bytes.insert(bytes.end(), p, p + sizeof(T));
    }
    static bool fitsImm32(int64_t v) { return v >= INT32_MIN && v <= INT32_MAX; }

    Emitter(Trace &t) : trace(t), cells(t.cells)
    {
        // Prologue: 5 callee-saved pushes -> 8 + 40 = 48 (16-byte aligned).
        emit({0x53, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57});
        if(SQJIT_ABI_WIN64) {
            emit({0x48, 0x89, 0xcb});       // mov rbx, rcx (cells)
            emit({0x49, 0x89, 0xd4});       // mov r12, rdx (refs)
            emit({0x4d, 0x89, 0xc5});       // mov r13, r8  (stack)
            emit({0x4d, 0x89, 0xce});       // mov r14, r9  (ctx)
            emit({0x48, 0x83, 0xec, 0x20}); // sub rsp, 32
        } else {
            emit({0x48, 0x89, 0xfb}); // mov rbx, rdi (cells)
            emit({0x49, 0x89, 0xf4}); // mov r12, rsi (refs)
            emit({0x49, 0x89, 0xd5}); // mov r13, rdx (stack)
            emit({0x49, 0x89, 0xce}); // mov r14, rcx (ctx)
        }
    }

    int reserveRaw(uint64_t raw, bool isConst = false)
    {
        cells.push_back(raw);
        cellConst.push_back(isConst);
        return (int)cells.size() - 1;
    }
    int reserveFloat(double x)
    {
        trace.usesFP = true;
        return reserveRaw(bits(x), false);
    }
    int reserveInt(SQInteger x) { return reserveRaw((uint64_t)x, false); }

    int floatConst(double x)
    {
        trace.usesFP = true;
        uint64_t raw = bits(x);
        auto r = floatConstants.emplace(raw, (int)cells.size());
        if(r.second) reserveRaw(raw, true);
        return r.first->second;
    }
    int intConst(SQInteger x)
    {
        uint64_t raw = (uint64_t)x;
        auto r = intConstants.emplace(raw, (int)cells.size());
        if(r.second) reserveRaw(raw, true);
        return r.first->second;
    }
    int floatSlot(Value x)
    {
        trace.usesFP = true;
        if(sq_type(x.sample) == OT_FLOAT && x.cell >= 0) return x.cell;
        if(sq_type(x.sample) == OT_INTEGER && x.cell >= 0) {
            auto key = std::make_tuple((int)I2F, (uintptr_t)0, x.cell, -1, -1);
            auto id = common.emplace(key, (int)cells.size());
            if(id.second) {
                reserveFloat((double)_integer(x.sample));
                nodes.push_back({I2F, 0, x.cell, -1, -1, id.first->second, 0});
            }
            return id.first->second;
        }
        return floatConst(x.number());
    }
    int intSlot(Value x)
    {
        if(x.cell >= 0) return x.cell;
        return intConst(_integer(x.sample));
    }

    void publish(Value x)
    {
        if(x.cell >= 0) outputs.push_back(x.cell);
    }

    void recordFloat(Value &r, uintptr_t op, int a, int b = -1, int c = -1)
    {
        trace.usesFP = true;
        Kind k = op < 256 ? FArith : (op == (uintptr_t)negate || op == (uintptr_t)(double (*)(double))std::fabs ||
                                      op == (uintptr_t)sq_native_math_spec(SQ_NATIVE_MATH_FABS)->unary ||
                                      op == (uintptr_t)sq_native_math_spec(SQ_NATIVE_MATH_SQRT)->unary)
                                         ? FUnary
                                         : FCall;
        auto key = std::make_tuple((int)k, op, a, b, c);
        auto id = common.emplace(key, (int)cells.size());
        r.cell = id.first->second;
        if(id.second) {
            reserveFloat(r.number());
            nodes.push_back({k, op, a, b, c, r.cell, 0});
        }
    }

    void recordInt(Value &r, IntOp op, int a, int b = -1)
    {
        Kind k = (op == IOP_DIV || op == IOP_MOD) ? IDivMod
                 : (op == IOP_NEG || op == IOP_BWNOT || op == IOP_ABS) ? IUnary
                                                                        : IArith;
        if(k != IDivMod) {
            auto key = std::make_tuple((int)k, (uintptr_t)op, a, b, -1);
            auto id = common.emplace(key, (int)cells.size());
            r.cell = id.first->second;
            if(id.second) {
                reserveInt(_integer(r.sample));
                nodes.push_back({k, (uintptr_t)op, a, b, -1, r.cell, 0});
            }
        } else {
            r.cell = reserveInt(_integer(r.sample));
            nodes.push_back({k, (uintptr_t)op, a, b, -1, r.cell, 0});
        }
    }

    int testFloat(int op, Value a, Value b)
    {
        trace.usesFP = true;
        int expected = comparison(op)(a.number(), b.number());
        if(a.cell >= 0 || b.cell >= 0) {
            int lhs = floatSlot(a), rhs = floatSlot(b);
            if(common.emplace(std::make_tuple((int)FCmpGuard, (uintptr_t)op, lhs, rhs, -1), -1).second)
                nodes.push_back({FCmpGuard, (uintptr_t)op, lhs, rhs, -1, -1, expected});
        }
        return expected;
    }

    void testInt(int op, Value a, Value b, int expected)
    {
        if(a.cell >= 0 || b.cell >= 0) {
            int lhs = intSlot(a), rhs = intSlot(b);
            if(common.emplace(std::make_tuple((int)ICmpGuard, (uintptr_t)op, lhs, rhs, expected), -1).second)
                nodes.push_back({ICmpGuard, (uintptr_t)op, lhs, rhs, -1, -1, expected});
        }
    }

    void guardIntTruth(Value x, bool expected)
    {
        if(x.cell >= 0) {
            if(common.emplace(std::make_tuple((int)ITruthGuard, (uintptr_t)0, x.cell, (int)expected, -1), -1).second)
                nodes.push_back({ITruthGuard, 0, x.cell, -1, -1, -1, expected ? 1 : 0});
        }
    }

    void guardIntConst(Value x, SQInteger expected)
    {
        if(x.cell >= 0) {
            int cc = intConst(expected);
            if(common.emplace(std::make_tuple((int)IEqConst, (uintptr_t)0, x.cell, cc, -1), -1).second)
                nodes.push_back({IEqConst, 0, x.cell, cc, -1, -1, 0});
        }
    }

    template <class Fn, class... Args> Value invoke(Fn fn, Args... args)
    {
        trace.usesFP = true;
        Value result = floating(fn(args.number()...));
        int ids[] = {floatSlot(args)..., -1, -1};
        recordFloat(result, (uintptr_t)fn, ids[0], ids[1], ids[2]);
        return result;
    }

    void addInputStep(int inputIdx)
    {
        const auto &in = trace.inputs[inputIdx];
        switch(in.source) {
        case Input::Stack: nodes.push_back({LoadStack, (uintptr_t)inputIdx, -1, -1, -1, in.value.cell, 0}); break;
        case Input::Field: nodes.push_back({LoadField, (uintptr_t)inputIdx, -1, -1, -1, in.value.cell, 0}); break;
        case Input::Element: nodes.push_back({LoadElemConst, (uintptr_t)inputIdx, -1, -1, -1, in.value.cell, 0}); break;
        case Input::DynElement:
            nodes.push_back({LoadElemDyn, (uintptr_t)inputIdx, -1, in.index, -1, in.value.cell, 0});
            break;
        case Input::OuterObj: nodes.push_back({LoadOuterObj, (uintptr_t)inputIdx, -1, -1, -1, -1, 0}); break;
        case Input::OuterVal:
            nodes.push_back({LoadOuterVal, (uintptr_t)inputIdx, -1, -1, -1, in.value.cell, 0});
            break;
        case Input::Length:
            nodes.push_back({CheckLength, (uintptr_t)inputIdx, -1, -1, -1, -1, 0});
            break;
        default:
            nodes.push_back({CppInput, (uintptr_t)inputIdx, -1, -1, -1, in.value.cell, 0});
            break;
        }
    }

    void addDistinct(int a, int b) { nodes.push_back({CheckDistinct, 0, a, b, -1, -1, 0}); }

    void branch(unsigned char condition)
    {
        emit({0x0f, condition});
        misses.push_back(bytes.size());
        data<int32_t>(0);
    }
    void call(uintptr_t fn)
    {
        emit({0x48, 0xb8});
        data(fn);
        emit({0xff, 0xd0});
    }
    void xmmMem(unsigned char op, int reg, int cell)
    {
        emit({0xf2, 0x0f, op, (unsigned char)(0x83 + (reg << 3))});
        data<int32_t>(cell * 8);
    }
    void xmmReg(unsigned char op, int dst, int src)
    {
        emit({0xf2, 0x0f, op, (unsigned char)(0xc0 + (dst << 3) + src)});
    }
    void emitMovRaxFromRef(int obj)
    {
        emit({0x49, 0x8b, 0x84, 0x24});
        data<int32_t>(obj * 16 + 8);
    }
    void emitCmpRaxRef(int obj)
    {
        emit({0x49, 0x3b, 0x84, 0x24});
        data<int32_t>(obj * 16 + 8);
    }
    void emitStoreRef(int obj, int32_t tag)
    {
        emit({0x41, 0xc7, 0x84, 0x24});
        data<int32_t>(obj * 16);
        data<int32_t>(tag);
        emit({0x49, 0x89, 0x84, 0x24});
        data<int32_t>(obj * 16 + 8);
    }
    void emitLoadCacheReg(int r, int cell)
    {
        emit({0x4c, 0x8b, (unsigned char)(0x83 | (r << 3))});
        data<int32_t>(cell * 8);
    }
    void emitStoreCacheReg(int r, int cell)
    {
        emit({0x4c, 0x89, (unsigned char)(0x83 | (r << 3))});
        data<int32_t>(cell * 8);
    }
    void emitMovRaxToCache(int r) { emit({0x49, 0x89, (unsigned char)(0xc0 + r)}); }
    void emitMovCacheToReg(int r, int dst)
    {
        // dst: 0=rax, 1=rcx, 2=rdx
        emit({0x4c, 0x89, (unsigned char)(0xc0 + (r << 3) + dst)});
    }
    void emitLoadCellToReg(int dst, int cell)
    {
        // mov rax/rcx/rdx, [rbx + cell*8]
        emit({0x48, 0x8b, (unsigned char)(0x83 | (dst << 3))});
        data<int32_t>(cell * 8);
    }
    void emitStoreRaxToCell(int cell)
    {
        emit({0x48, 0x89, 0x83});
        data<int32_t>(cell * 8);
    }

    void lower()
    {
        std::vector<int> uses(cells.size());
        for(int n : outputs) ++uses[n];
        auto isPure = [](Kind k) { return k == FArith || k == FUnary || k == FCall || k == I2F || k == IArith || k == IUnary; };
        for(auto i = nodes.rbegin(); i != nodes.rend(); ++i) {
            if(isPure(i->kind) && i->out >= 0 && !uses[i->out]) continue;
            switch(i->kind) {
            case FArith:
            case FUnary:
            case FCall:
            case FCmpGuard:
            case I2F:
            case IArith:
            case IUnary:
            case IDivMod:
            case ICmpGuard:
            case ITruthGuard:
            case IEqConst:
                if(i->a >= 0) ++uses[i->a];
                if(i->b >= 0) ++uses[i->b];
                if(i->c >= 0) ++uses[i->c];
                break;
            case LoadElemDyn:
                if(i->b >= 0) ++uses[i->b];
                break;
            default: break;
            }
        }

        // XMM register allocator (caller-saved XMM0..5 on Win64, XMM0..7 on SysV).
        constexpr int xmmCount = SQJIT_ABI_WIN64 ? 6 : 8;
        int xmmHeld[xmmCount];
        bool xmmDirty[xmmCount] = {};
        std::fill(xmmHeld, xmmHeld + xmmCount, -1);
        auto spillXmm = [&](int r) {
            if(xmmDirty[r] && uses[xmmHeld[r]]) xmmMem(0x11, r, xmmHeld[r]);
            xmmHeld[r] = -1;
            xmmDirty[r] = false;
        };
        auto flushXmm = [&]() {
            for(int r = 0; r < xmmCount; ++r) spillXmm(r);
        };
        auto residentXmm = [&](int n) {
            for(int r = 0; r < xmmCount; ++r)
                if(xmmHeld[r] == n) return r;
            return -1;
        };
        auto freeXmm = [&](int avoid) {
            int best = -1;
            for(int r = 0; r < xmmCount; ++r) {
                if(r == avoid) continue;
                if(xmmHeld[r] < 0 || !uses[xmmHeld[r]]) return r;
                if(best < 0 || xmmHeld[r] < xmmHeld[best]) best = r;
            }
            return best;
        };
        auto acquireXmm = [&](int n, int avoid) {
            int r = residentXmm(n);
            if(r < 0) {
                r = freeXmm(avoid);
                spillXmm(r);
                xmmMem(0x10, r, n);
                xmmHeld[r] = n;
            }
            return r;
        };
        auto takeXmm = [&](int n) {
            int r = acquireXmm(n, -1);
            if(uses[n] > 1) {
                int copy = freeXmm(r);
                spillXmm(copy);
                xmmReg(0x10, copy, r);
                r = copy;
            }
            return r;
        };

        // 4-register GPR cache in r8..r11 (caller-saved on both SysV & Win64).
        constexpr int intCount = 4;
        int intHeld[intCount] = {-1, -1, -1, -1};
        bool intDirty[intCount] = {};
        auto spillInt = [&](int r) {
            if(intDirty[r] && intHeld[r] >= 0 && uses[intHeld[r]]) emitStoreCacheReg(r, intHeld[r]);
            intHeld[r] = -1;
            intDirty[r] = false;
        };
        auto flushInt = [&]() {
            for(int r = 0; r < intCount; ++r) spillInt(r);
        };
        auto flushAll = [&]() {
            flushXmm();
            flushInt();
        };
        auto residentInt = [&](int n) {
            for(int r = 0; r < intCount; ++r)
                if(intHeld[r] == n) return r;
            return -1;
        };
        auto freeInt = [&]() {
            int best = -1;
            for(int r = 0; r < intCount; ++r) {
                if(intHeld[r] < 0 || !uses[intHeld[r]]) return r;
                if(best < 0 || intHeld[r] < intHeld[best]) best = r;
            }
            return best;
        };
        auto loadIntTo = [&](int dst, int cell) {
            int r = residentInt(cell);
            if(r >= 0) {
                emitMovCacheToReg(r, dst);
                return;
            }
            if(cellConst[cell]) {
                int64_t v = (int64_t)cells[cell];
                if(v == 0) {
                    emit({0x31, (unsigned char)(0xc0 + (dst << 3) + dst)}); // xor eax/ecx/edx, self
                } else if(v > 0 && v <= INT32_MAX) {
                    emit({(unsigned char)(0xb8 + dst)});
                    data<uint32_t>((uint32_t)v);
                } else {
                    emit({0x48, (unsigned char)(0xb8 + dst)});
                    data<uint64_t>((uint64_t)v);
                }
                return;
            }
            emitLoadCellToReg(dst, cell);
        };
        auto storeRaxInt = [&](int cell) {
            if(cell < 0 || !uses[cell]) return;
            int r = residentInt(cell);
            if(r < 0) {
                r = freeInt();
                spillInt(r);
            }
            emitMovRaxToCache(r);
            intHeld[r] = cell;
            intDirty[r] = true;
        };

        // Cache the most recently accessed object pointer in callee-saved r15.
        int lastRefObj = -1;
        auto loadBaseToR15 = [&](int obj) {
            if(lastRefObj != obj) {
                // mov r15, [r12 + obj*16 + 8]
                emit({0x4d, 0x8b, 0xbc, 0x24});
                data<int32_t>(obj * 16 + 8);
                lastRefObj = obj;
            }
        };

        // Shared validator for rdx = const SQObject *x loaded by Load*.
        auto emitValidateAndLoad = [&](const Input &in) {
            const auto &v = in.value;
            const int32_t tag = (int32_t)sq_type(v.sample);
            // cmp dword [rdx], tag; jne miss
            emit({0x81, 0x3a});
            data<int32_t>(tag);
            branch(0x85);
            // mov rax, [rdx + 8]
            emit({0x48, 0x8b, 0x42, 0x08});
            if(v.cell >= 0) {
                if(uses[v.cell] > 0) {
                    if(tag == OT_INTEGER)
                        storeRaxInt(v.cell);
                    else
                        emitStoreRaxToCell(v.cell);
                }
            } else if(v.object >= 0) {
                if(in.alias) {
                    emitCmpRaxRef(v.object);
                    branch(0x85);
                }
                if(trace.shapes[v.object]) {
                    emit({0x48, 0xb9});
                    data<uint64_t>((uint64_t)trace.shapes[v.object]);
                    emit({0x48, 0x39, 0x88});
                    data<int32_t>((int32_t)offsetof(SQInstance, _class));
                    branch(0x85);
                } else if(trace.protos[v.object]) {
                    emit({0x48, 0xb9});
                    data<uint64_t>((uint64_t)trace.protos[v.object]);
                    emit({0x48, 0x39, 0x88});
                    data<int32_t>((int32_t)offsetof(SQClosure, _function));
                    branch(0x85);
                    emit({0x48, 0x83, 0xb8});
                    data<int32_t>((int32_t)offsetof(SQClosure, _env));
                    emit({0x00});
                    branch(0x85);
                } else if(tag == OT_OUTER) {
                    // Closed outer check: outer->_valptr == &outer->_value
                    emit({0x48, 0x8d, 0x88});
                    data<int32_t>((int32_t)offsetof(SQOuter, _value));
                    emit({0x48, 0x39, 0x88});
                    data<int32_t>((int32_t)offsetof(SQOuter, _valptr));
                    branch(0x85);
                }
                emitStoreRef(v.object, tag);
                // Cache freshly bound object pointer in r15.
                emit({0x49, 0x89, 0xc7}); // mov r15, rax
                lastRefObj = v.object;
            } else {
                emit({0x48, 0xb9});
                data<uint64_t>((uint64_t)_rawval(v.sample));
                emit({0x48, 0x39, 0xc8});
                branch(0x85);
            }
        };

        for(const auto &node : nodes) {
            if(isPure(node.kind) && node.out >= 0 && !uses[node.out]) continue;
            switch(node.kind) {
            case LoadStack: {
                const auto &in = trace.inputs[node.op];
                // lea rdx, [r13 + slot*16]
                emit({0x49, 0x8d, 0x95});
                data<int32_t>(in.index * 16);
                emitValidateAndLoad(in);
                break;
            }
            case LoadField: {
                const auto &in = trace.inputs[node.op];
                loadBaseToR15(in.base);
                // lea rdx, [r15 + offsetof(SQInstance, _values) + index*16]
                emit({0x49, 0x8d, 0x97});
                data<int32_t>((int32_t)(offsetof(SQInstance, _values) + in.index * 16));
                emitValidateAndLoad(in);
                break;
            }
            case LoadElemConst: {
                const auto &in = trace.inputs[node.op];
                loadBaseToR15(in.base);
                // cmp qword [r15 + RawSizeOffset()], imm32(index); jbe miss
                emit({0x49, 0x81, 0xbf});
                data<int32_t>((int32_t)SQArray::RawSizeOffset());
                data<int32_t>(in.index);
                branch(0x86); // jbe (size <= index -> miss)
                emit({0x49, 0x8b, 0x97});
                data<int32_t>((int32_t)SQArray::RawValuesOffset());
                if(in.index > 0) {
                    emit({0x48, 0x81, 0xc2});
                    data<int32_t>(in.index * 16);
                }
                emitValidateAndLoad(in);
                break;
            }
            case LoadElemDyn: {
                const auto &in = trace.inputs[node.op];
                loadIntTo(1, node.b); // rcx = idx
                loadBaseToR15(in.base);
                // cmp rcx, [r15 + RawSizeOffset()]; jae miss (unsigned: handles <0 and >=size)
                emit({0x49, 0x3b, 0x8f});
                data<int32_t>((int32_t)SQArray::RawSizeOffset());
                branch(0x83); // jae
                emit({0x49, 0x8b, 0x97});
                data<int32_t>((int32_t)SQArray::RawValuesOffset());
                emit({0x48, 0xc1, 0xe1, 0x04}); // shl rcx, 4
                emit({0x48, 0x01, 0xca});       // add rdx, rcx
                --uses[node.b];
                emitValidateAndLoad(in);
                break;
            }
            case LoadOuterObj: {
                const auto &in = trace.inputs[node.op];
                if(in.base >= 0) {
                    loadBaseToR15(in.base);
                    emit({0x49, 0x8b, 0x97});
                    data<int32_t>((int32_t)offsetof(SQClosure, _outervalues));
                } else {
                    emit({0x48, 0xb8});
                    data<uint64_t>((uint64_t)in.closure);
                    emit({0x48, 0x8b, 0x90});
                    data<int32_t>((int32_t)offsetof(SQClosure, _outervalues));
                }
                if(in.index > 0) {
                    emit({0x48, 0x81, 0xc2});
                    data<int32_t>(in.index * 16);
                }
                emitValidateAndLoad(in);
                break;
            }
            case LoadOuterVal: {
                const auto &in = trace.inputs[node.op];
                loadBaseToR15(in.base);
                emit({0x49, 0x8d, 0x97});
                data<int32_t>((int32_t)offsetof(SQOuter, _value));
                emitValidateAndLoad(in);
                break;
            }
            case CheckLength: {
                const auto &in = trace.inputs[node.op];
                loadBaseToR15(in.base);
                emit({0x48, 0xb9});
                data<uint64_t>((uint64_t)_integer(in.value.sample));
                emit({0x49, 0x39, 0x8f});
                data<int32_t>((int32_t)SQArray::RawSizeOffset());
                branch(0x85);
                break;
            }
            case CppInput: {
                flushAll();
                lastRefObj = -1;
                if(SQJIT_ABI_WIN64) {
                    emit({0x4c, 0x89, 0xf1}); // mov rcx, r14
                    emit({0xba});
                    data<int32_t>((int32_t)node.op); // mov edx, inputIdx
                } else {
                    emit({0x4c, 0x89, 0xf7}); // mov rdi, r14
                    emit({0xbe});
                    data<int32_t>((int32_t)node.op); // mov esi, inputIdx
                }
                call((uintptr_t)traceCppInput);
                emit({0x85, 0xc0}); // test eax, eax
                branch(0x84);       // jz miss
                break;
            }
            case CheckDistinct: {
                emitMovRaxFromRef(node.a);
                emitCmpRaxRef(node.b);
                branch(0x84); // je miss
                break;
            }
            case IArith: {
                loadIntTo(0, node.a); // rax = lhs
                const bool bConst = cellConst[node.b];
                const int64_t bVal = bConst ? (int64_t)cells[node.b] : 0;
                const bool useImm = bConst && fitsImm32(bVal);
                switch((IntOp)node.op) {
                case IOP_ADD:
                    if(useImm) {
                        emit({0x48, 0x05});
                        data<int32_t>((int32_t)bVal);
                    } else {
                        loadIntTo(1, node.b);
                        emit({0x48, 0x01, 0xc8});
                    }
                    break;
                case IOP_SUB:
                    if(useImm) {
                        emit({0x48, 0x2d});
                        data<int32_t>((int32_t)bVal);
                    } else {
                        loadIntTo(1, node.b);
                        emit({0x48, 0x29, 0xc8});
                    }
                    break;
                case IOP_MUL:
                    if(useImm) {
                        emit({0x48, 0x69, 0xc0});
                        data<int32_t>((int32_t)bVal);
                    } else {
                        loadIntTo(1, node.b);
                        emit({0x48, 0x0f, 0xaf, 0xc1});
                    }
                    break;
                case IOP_AND:
                    if(useImm) {
                        emit({0x48, 0x25});
                        data<int32_t>((int32_t)bVal);
                    } else {
                        loadIntTo(1, node.b);
                        emit({0x48, 0x21, 0xc8});
                    }
                    break;
                case IOP_OR:
                    if(useImm) {
                        emit({0x48, 0x0d});
                        data<int32_t>((int32_t)bVal);
                    } else {
                        loadIntTo(1, node.b);
                        emit({0x48, 0x09, 0xc8});
                    }
                    break;
                case IOP_XOR:
                    if(useImm) {
                        emit({0x48, 0x35});
                        data<int32_t>((int32_t)bVal);
                    } else {
                        loadIntTo(1, node.b);
                        emit({0x48, 0x31, 0xc8});
                    }
                    break;
                case IOP_SHL:
                    if(bConst) {
                        emit({0x48, 0xc1, 0xe0, (unsigned char)(bVal & 63)});
                    } else {
                        loadIntTo(1, node.b);
                        emit({0x48, 0xd3, 0xe0});
                    }
                    break;
                case IOP_SHR:
                    if(bConst) {
                        emit({0x48, 0xc1, 0xf8, (unsigned char)(bVal & 63)});
                    } else {
                        loadIntTo(1, node.b);
                        emit({0x48, 0xd3, 0xf8});
                    }
                    break;
                case IOP_USHR:
                    if(bConst) {
                        emit({0x48, 0xc1, 0xe8, (unsigned char)(bVal & 63)});
                    } else {
                        loadIntTo(1, node.b);
                        emit({0x48, 0xd3, 0xe8});
                    }
                    break;
                case IOP_MIN:
                case IOP_MAX:
                    loadIntTo(1, node.b);
                    emit({0x48, 0x39, 0xc1}); // cmp rcx, rax
                    emit({0x48, 0x0f, (unsigned char)(node.op == IOP_MIN ? 0x4c : 0x4f), 0xc1}); // cmovl/cmovg rax, rcx
                    break;
                default: break;
                }
                --uses[node.a];
                --uses[node.b];
                storeRaxInt(node.out);
                break;
            }
            case IUnary: {
                loadIntTo(0, node.a);
                if(node.op == IOP_NEG)
                    emit({0x48, 0xf7, 0xd8}); // neg rax
                else if(node.op == IOP_BWNOT)
                    emit({0x48, 0xf7, 0xd0}); // not rax
                else if(node.op == IOP_ABS) {
                    emit({0x48, 0x89, 0xc2});       // mov rdx, rax
                    emit({0x48, 0xc1, 0xfa, 0x3f}); // sar rdx, 63
                    emit({0x48, 0x31, 0xd0});       // xor rax, rdx
                    emit({0x48, 0x29, 0xd0});       // sub rax, rdx
                }
                --uses[node.a];
                storeRaxInt(node.out);
                break;
            }
            case IDivMod: {
                loadIntTo(0, node.a);
                loadIntTo(1, node.b);
                // Guard rcx != 0
                emit({0x48, 0x85, 0xc9});
                branch(0x84);
                // Guard !(rax == INT64_MIN && rcx == -1)
                emit({0x48, 0x83, 0xf9, 0xff}); // cmp rcx, -1
                emit({0x75, 0x00});             // jne ok (patched below)
                size_t skipPos = bytes.size() - 1;
                emit({0x48, 0xba});
                data<uint64_t>(UINT64_C(0x8000000000000000)); // mov rdx, INT64_MIN
                emit({0x48, 0x39, 0xd0});                     // cmp rax, rdx
                branch(0x84);                                 // je miss
                bytes[skipPos] = (unsigned char)(bytes.size() - skipPos - 1);
                emit({0x48, 0x99});       // cqo
                emit({0x48, 0xf7, 0xf9}); // idiv rcx
                if(node.op == IOP_MOD) emit({0x48, 0x89, 0xd0}); // mov rax, rdx
                --uses[node.a];
                --uses[node.b];
                storeRaxInt(node.out);
                break;
            }
            case ICmpGuard: {
                loadIntTo(0, node.a);
                const bool bConst = cellConst[node.b];
                const int64_t bVal = bConst ? (int64_t)cells[node.b] : 0;
                if(bConst && fitsImm32(bVal)) {
                    emit({0x48, 0x3d});
                    data<int32_t>((int32_t)bVal);
                } else {
                    loadIntTo(1, node.b);
                    emit({0x48, 0x39, 0xc8}); // cmp rax, rcx
                }
                unsigned char jcc = 0x85;
                switch((int)node.op) {
                case Equal: jcc = node.expected ? 0x85 : 0x84; break;
                case CMP_L: jcc = node.expected ? 0x8d : 0x8c; break;
                case CMP_LE: jcc = node.expected ? 0x8f : 0x8e; break;
                case CMP_G: jcc = node.expected ? 0x8e : 0x8f; break;
                case CMP_GE: jcc = node.expected ? 0x8c : 0x8d; break;
                case CMP_3W:
                    jcc = node.expected == 0 ? 0x85 : node.expected < 0 ? 0x8d : 0x8e;
                    break;
                default: break;
                }
                branch(jcc);
                --uses[node.a];
                --uses[node.b];
                break;
            }
            case ITruthGuard: {
                loadIntTo(0, node.a);
                emit({0x48, 0x85, 0xc0}); // test rax, rax
                branch(node.expected ? 0x84 : 0x85);
                --uses[node.a];
                break;
            }
            case IEqConst: {
                loadIntTo(0, node.a);
                const int64_t v = (int64_t)cells[node.b];
                if(fitsImm32(v)) {
                    emit({0x48, 0x3d});
                    data<int32_t>((int32_t)v);
                } else {
                    emit({0x48, 0xb9});
                    data<uint64_t>((uint64_t)v);
                    emit({0x48, 0x39, 0xc8});
                }
                branch(0x85);
                --uses[node.a];
                --uses[node.b];
                break;
            }
            case I2F: {
                loadIntTo(0, node.a);
                int r = freeXmm(-1);
                spillXmm(r);
                // xorps xmm(r), xmm(r) to break false dependency before cvtsi2sd
                emit({0x0f, 0x57, (unsigned char)(0xc0 + (r << 3) + r)});
                emit({0xf2, 0x48, 0x0f, 0x2a, (unsigned char)(0xc0 + (r << 3))});
                --uses[node.a];
                xmmHeld[r] = node.out;
                xmmDirty[r] = true;
                break;
            }
            case FCmpGuard: {
                uintptr_t op = node.op;
                if((op & 7) == CMP_L || (op & 7) == CMP_GE) {
                    int rb = acquireXmm(node.b, -1), ra = acquireXmm(node.a, rb);
                    emit({0x66, 0x0f, 0x2e, (unsigned char)(0xc0 + (rb << 3) + ra)});
                    branch((node.expected != 0) == ((op & 7) == CMP_L) ? 0x86 : 0x87);
                } else {
                    flushAll();
                    xmmMem(0x10, 0, node.a);
                    xmmMem(0x10, 1, node.b);
                    call((uintptr_t)comparison((int)op));
                    emit({0x83, 0xf8, (unsigned char)node.expected});
                    branch(0x85);
                }
                --uses[node.a];
                --uses[node.b];
                break;
            }
            case FArith: {
                int r = takeXmm(node.a);
                int rhs = residentXmm(node.b);
                if(rhs >= 0)
                    xmmReg((unsigned char)node.op, r, rhs);
                else
                    xmmMem((unsigned char)node.op, r, node.b);
                --uses[node.a];
                --uses[node.b];
                xmmHeld[r] = node.out;
                xmmDirty[r] = true;
                break;
            }
            case FUnary: {
                int r = takeXmm(node.a);
                if(node.op == (uintptr_t)sq_native_math_spec(SQ_NATIVE_MATH_SQRT)->unary) {
                    xmmReg(0x51, r, r);
                } else {
                    int sign = freeXmm(r);
                    spillXmm(sign);
                    double mask = -0.0;
                    if(node.op != (uintptr_t)negate) {
                        uint64_t raw = UINT64_C(0x7fffffffffffffff);
                        memcpy(&mask, &raw, 8);
                    }
                    xmmMem(0x10, sign, floatConst(mask));
                    emit({0x66, 0x0f, (unsigned char)(node.op == (uintptr_t)negate ? 0x57 : 0x54),
                          (unsigned char)(0xc0 + (r << 3) + sign)});
                }
                --uses[node.a];
                xmmHeld[r] = node.out;
                xmmDirty[r] = true;
                break;
            }
            case FCall: {
                flushAll();
                xmmMem(0x10, 0, node.a);
                if(node.b >= 0) xmmMem(0x10, 1, node.b);
                if(node.c >= 0) xmmMem(0x10, 2, node.c);
                call(node.op);
                --uses[node.a];
                if(node.b >= 0) --uses[node.b];
                if(node.c >= 0) --uses[node.c];
                xmmHeld[0] = node.out;
                xmmDirty[0] = true;
                break;
            }
            }
        }
        flushAll();
    }

    bool install(SQJitCode &code)
    {
        emit({0xb8, 1, 0, 0, 0, 0xeb, 2});
        for(auto pos : misses) {
            int32_t delta = (int32_t)(bytes.size() - pos - 4);
            memcpy(bytes.data() + pos, &delta, 4);
        }
        emit({0x31, 0xc0});
        if(SQJIT_ABI_WIN64) emit({0x48, 0x83, 0xc4, 0x20});
        emit({0x41, 0x5f, 0x41, 0x5e, 0x41, 0x5d, 0x41, 0x5c, 0x5b, 0xc3});
        return code.Install(bytes.data(), bytes.size());
    }
};

// Compact check/write helpers for large plain-field commit batches.
struct Fields {
    std::vector<unsigned char> bytes;
    std::vector<size_t> misses;
    int owner = -1;
    void emit(std::initializer_list<unsigned char> b) { bytes.insert(bytes.end(), b); }
    template <class T> void data(T x)
    {
        auto p = reinterpret_cast<const unsigned char *>(&x);
        bytes.insert(bytes.end(), p, p + sizeof(T));
    }
    void branch(unsigned char condition)
    {
        emit({0x0f, condition});
        misses.push_back(bytes.size());
        data<int32_t>(0);
    }
    Fields(Trace &trace)
    {
        emit({0x53, 0x48, 0x89, SQJIT_ABI_WIN64 ? 0xcb : 0xfb});
        emit({0x48, 0xba});
        data((uintptr_t)trace.refs.data()); // mov rdx, refs
    }
    int address(int base, int index, bool isOuter)
    {
        if(owner != base) {
            emit({0x48, 0x8b, 0x82});
            data<int32_t>(base * sizeof(SQObject) + offsetof(SQObject, _unVal));
            owner = base;
        }
        return isOuter ? (int)offsetof(SQOuter, _value)
                       : (int)(offsetof(SQInstance, _values) + index * sizeof(SQObjectPtr));
    }
    void operand(int reg, int disp)
    {
        if(disp < 128)
            emit({(unsigned char)(0x40 | (reg << 3)), (unsigned char)disp});
        else {
            emit({(unsigned char)(0x80 | (reg << 3))});
            data<int32_t>(disp);
        }
    }
    void check(const Trace &trace)
    {
        emit({0x31, 0xc9});
        for(auto &s : trace.plain) {
            if(s.provenScalar) continue;
            int offset = address(s.base, s.index, s.isOuter);
            emit({0x0b});
            operand(1, offset + offsetof(SQObject, _type));
        }
        emit({0xf7, 0xc1});
        data<int32_t>(SQOBJECT_REF_COUNTED);
        branch(0x85);
    }
    void write(const Trace &trace)
    {
        for(auto &s : trace.plain) {
            int offset = address(s.base, s.index, s.isOuter);
            emit({0xc7});
            operand(0, offset + offsetof(SQObject, _type));
            data<int32_t>(sq_type(s.value));
            if(s.cell >= 0) {
                emit({0x48, 0x8b, 0x8b});
                data<int32_t>(s.cell * 8);
            } else {
                emit({0x48, 0xb9});
                data<uint64_t>(_rawval(s.value));
            }
            emit({0x48, 0x89});
            operand(1, offset + offsetof(SQObject, _unVal));
        }
    }
    bool install(SQJitCode &code)
    {
        emit({0xb8, 1, 0, 0, 0, 0xeb, 2});
        for(auto pos : misses) {
            int32_t delta = (int32_t)(bytes.size() - pos - 4);
            memcpy(bytes.data() + pos, &delta, 4);
        }
        emit({0x31, 0xc0, 0x5b, 0xc3});
        return code.Install(bytes.data(), bytes.size());
    }
};
