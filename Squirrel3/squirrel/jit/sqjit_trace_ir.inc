// Both native backends lower the same bounded call path. Every numeric
// definition gets a private cell. Object inputs and guards remain ordered.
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

struct TracePlan {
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
    std::vector<uint64_t> &cells;
    std::vector<bool> cellConst;
    std::map<uint64_t, int> floatConstants;
    std::map<uint64_t, int> intConstants;
    std::vector<Node> nodes;
    std::map<std::tuple<int, uintptr_t, int, int, int>, int> common;
    std::vector<int> outputs;

    explicit TracePlan(Trace &t) : trace(t), cells(t.cells) {}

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

    static bool isPure(Kind k)
    {
        return k == FArith || k == FUnary || k == FCall || k == I2F || k == IArith || k == IUnary;
    }

    std::vector<int> useCounts() const
    {
        std::vector<int> uses(cells.size());
        for(int n : outputs) ++uses[n];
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
        return uses;
    }
};
