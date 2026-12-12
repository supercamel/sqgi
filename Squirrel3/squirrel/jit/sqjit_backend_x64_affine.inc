// A short counted loop may call one of two inlined closures, with the
// choice fixed for the whole loop. Evaluate each path symbolically over
// integer addition, subtraction and multiplication by a constant. These
// operations are distributive even when the machine result wraps. The
// caller has ruled out floating point and the leaf plan requires integer
// operands for all remaining arithmetic, including the loop-carried sum.
namespace {
struct AffineValue {
    // Negative slots denote an unknown value (-2) or a constant (-1).
    SQInteger slot, scale, bias;
    bool combine(SQOpcode op, AffineValue l, AffineValue r) {
        if(l.slot == -2 || r.slot == -2) return false;
        if(op == _OP_MUL) {
            if(l.slot < 0) std::swap(l,r);
            if(r.slot >= 0) return false;
            *this = {l.slot, l.scale*r.bias, l.bias*r.bias};
        } else {
            if(l.slot >= 0 && r.slot >= 0 && l.slot != r.slot) return false;
            SQInteger sign = op == _OP_ADD ? 1 : -1;
            *this = {std::max(l.slot,r.slot), l.scale+sign*r.scale, l.bias+sign*r.bias};
        }
        // Restrict coefficients to signed immediates. Each intermediate
        // above then fits in 64 bits, including the product of two INT_MINs.
        return scale >= INT32_MIN && scale <= INT32_MAX && bias >= INT32_MIN && bias <= INT32_MAX;
    }
};

bool fold_callback_loop(std::vector<SQInstruction> &code, SQInteger slots)
{
    const SQInteger count = code.size();
    SQBytecodeAnalysis a;
    if(!a.Build(code.data(), count, slots)) return false;
    for(SQInteger back = 0; back < count-1; ++back) {
        const auto head = a.facts[back].target;
        if(code[back].op != _OP_JMP || head < 2 || back-head < 5 || back-head > 64) continue;
        const auto &seed = code[head-2], &start = code[head-1], &limit = code[head];
        const auto &test = code[head+1], &step = code[back-1];
        if(seed.op != _OP_LOADINT || start.op != _OP_LOADINT || limit.op != _OP_LOADINT ||
           test.op != _OP_JCMP || test._arg3 != CMP_L || a.facts[head+1].target != back+1 ||
           step.op != _OP_PINCL || step._arg3 != 1 || a.leaders[head-1]) continue;
        const SQInteger dst = seed._arg0, iv = start._arg0, tmp = limit._arg0;
        const SQInteger begin = start._arg1, end = limit._arg1;
        if(dst == iv || dst == tmp || iv == tmp || end <= begin || end-begin > 32 ||
           test._arg2 != iv || test._arg0 != tmp || step._arg1 != iv ||
           step._arg0 == iv || step._arg0 == dst) continue;

        // No alternate entrances, secondary exits, or live effects other
        // than the accumulator. Keep the original comparison and its types.
        SQSlotSet writes;
        SQInteger branch = -1;
        bool valid = true;
        for(SQInteger ip = 0; ip < count && valid; ++ip) {
            SQInteger target = a.facts[ip].target;
            if(ip < head || ip > back) {
                if(target >= head && target <= back) valid = false;
                continue;
            }
            writes |= a.facts[ip].writes;
            if(ip < head+2 || ip >= back-1) continue;
            if(a.facts[ip].writes.test(iv)) valid = false;
            switch(code[ip].op) {
            case _OP_LOADINT: case _OP_MOVE: case _OP_ADD: case _OP_SUB: case _OP_MUL: break;
            case _OP_EQ:
                if(branch >= 0 || ip <= head+2 || ip+1 >= back-1 || code[ip]._arg3 ||
                   code[ip-1].op != _OP_LOADINT || code[ip-1]._arg0 != code[ip]._arg1 ||
                   code[ip+1].op != _OP_JZ || code[ip+1]._arg0 != code[ip]._arg0 ||
                   a.leaders[ip] || a.leaders[ip+1]) valid = false;
                branch = ip;
                break;
            case _OP_JZ:
                if(branch != ip-1) valid = false;
                // fall through
            case _OP_JMP:
                if(branch < 0 || target <= ip || target > back-1) valid = false;
                break;
            default: valid = false;
            }
        }
        if(!valid || branch < 0 || writes.test(code[branch]._arg2)) continue;
        auto live = writes & a.live_in[back+1];
        if(!live.test(dst) || live.count() != 1) continue;

        std::vector<SQInstruction> replacement(code.begin()+branch-1,code.begin()+branch+2);
        size_t done = 0;
        for(int arm = 0; arm < 2 && valid; ++arm) {
            std::vector<AffineValue> values(slots, AffineValue{-2,0,0});
            for(SQInteger n = 1; n < slots; ++n)
                if(!writes.test(n)) values[n] = {n,1,0};
            values[dst] = {-1,0,seed._arg1};
            for(SQInteger k = begin; k < end && valid; ++k) {
                values[iv] = {-1,0,k};
                values[tmp] = {-1,0,end};
                for(SQInteger ip = head+2; ip < back-1 && valid; ++ip) {
                    const auto &op = code[ip];
                    switch(op.op) {
                    case _OP_LOADINT: values[op._arg0] = {-1,0,op._arg1}; break;
                    case _OP_MOVE: values[op._arg0] = values[op._arg1]; break;
                    case _OP_EQ: values[op._arg0] = {-2,0,0}; break;
                    case _OP_JZ: if(!arm) break;
                        // fall through
                    case _OP_JMP: ip = a.facts[ip].target-1; break;
                    default:
                        valid = values[op._arg0].combine((SQOpcode)op.op,values[op._arg2],values[op._arg1]);
                    }
                }
                if(step._arg0 != 255) values[step._arg0] = {-1,0,k};
            }
            const auto &v = values[dst];
            if(!valid || v.slot < 0) { valid = false; break; }
            replacement.emplace_back(_OP_LOADINT, tmp, v.scale);
            replacement.emplace_back(_OP_MUL, dst, tmp, v.slot);
            replacement.emplace_back(_OP_LOADINT, tmp, v.bias);
            replacement.emplace_back(_OP_ADD, dst, tmp, dst);
            if(!arm) {
                done = replacement.size();
                replacement.emplace_back(_OP_JMP);
                replacement[2]._arg1 = replacement.size()-3;
            }
        }
        if(!valid || (SQInteger)replacement.size() > back-head+1) continue;
        replacement[done]._arg1 = replacement.size()-done-1;
        std::copy(replacement.begin(),replacement.end(),code.begin()+head);
        std::fill(code.begin()+head+replacement.size(),code.begin()+back+1,SQInstruction(_OP_LINE));
        return true;
    }
    return false;
}
}
