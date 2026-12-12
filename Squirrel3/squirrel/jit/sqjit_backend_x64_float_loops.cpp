#include "sqpcheader.h"
#include "sqfuncproto.h"
#include "sqjit_backend_x64_float_loops.h"

SQJitX64FloatLoops::SQJitX64FloatLoops(SQFunctionProto *proto, const SQBytecodeAnalysis &analysis,
    SQInteger first, SQInteger last, bool enabled, bool private_iteration) : _proto(proto), _analysis(analysis)
{
    if(!enabled) return;
    SQInteger head = first;
    for(SQInteger ip=first; ip<=last; ++ip) {
        if(analysis.leaders[ip]) head = ip;
        SQOpcode op = (SQOpcode)proto->_instructions[ip].op;
        SQInteger end = analysis.facts[ip].target;
        // The arena accepts only arrays and tables. POSTFOREACH is a
        // generator-only test there, so there is just one exhaustion edge.
        const bool iterator = private_iteration && op == _OP_FOREACH && ip+1 <= last &&
            proto->_instructions[ip+1].op == _OP_POSTFOREACH;
        if((op != _OP_JCMP && op != _OP_JZ && !iterator) || end <= ip || end > last + 1) continue;
        bool valid = true, backedge = false;
        for(SQInteger n=first; n<=last && valid; ++n) {
            const SQBytecodeFacts &f = analysis.facts[n];
            if(n < head || n >= end) {
                // An external jump cannot bypass the initial register setup.
                if(f.target >= head && f.target < end) valid = false;
                continue;
            }
            if(n == ip || (iterator && n == ip+1)) continue;
            if(iterator && (f.target == ip+1 || f.target == ip+2)) valid = false;
            if(f.target == head && proto->_instructions[n].op == _OP_JMP) backedge = true;
            else if(f.target >= 0 && (f.target <= n || f.target >= end)) valid = false;
            if(!f.fallthrough && f.target < 0) valid = false;
            if(n == end - 1 && f.fallthrough) valid = false;
        }
        if(valid && backedge && analysis.leaders[head]) {
            _headers.emplace(head, Header{ip, {}});
            _tests.emplace(ip, head);
        }
    }
}

bool SQJitX64FloatLoops::Enter(SQInteger ip, SQJitNativeCodeBuffer &buf, const SQJitSlotState *state)
{
    // This successor has only the header's hot edge: side entries and other
    // backedges were excluded. Its register state already agrees.
    auto body = _tests.find(ip - 1);
    if(ip >= 2 && _proto->_instructions[ip-1].op == _OP_POSTFOREACH) body = _tests.find(ip-2);
    if(body != _tests.end() && !_headers.at(body->second).slots.empty()) return true;
    auto found = _headers.find(ip);
    if(found == _headers.end()) return sqjit_native_flush_float_cache(&buf);
    auto &slots = found->second.slots;
    for(SQInteger n=0; n<_proto->_stacksize && slots.size()<SQJitNativeCodeBuffer::FLOAT_REGISTERS; ++n)
        if(_analysis.live_in[ip].test(n) && state[n].kind == SQ_JIT_SLOT_FLOAT)
            slots.push_back(n);
    // Computing a loop bound before the comparison competes with the
    // body for registers. Keep at least two free even on Win64, where
    // only four volatile XMM registers are available to the cache.
    if(found->second.test != ip && slots.size() > 2) slots.clear();
    return sqjit_native_reconcile_float_registers(&buf, slots);
}

SQJitX64FloatSnapshot::SQJitX64FloatSnapshot(const SQJitNativeCodeBuffer &buf)
{
    for(int n=0; n<SQJitNativeCodeBuffer::FLOAT_REGISTERS; ++n) {
        saved[n] = buf.float_slots[n];
        aliases[n] = buf.float_aliases[n];
    }
}

bool SQJitX64FloatSnapshot::Restore(SQJitNativeCodeBuffer &buf, bool reload) const
{
    for(int n=0; n<SQJitNativeCodeBuffer::FLOAT_REGISTERS; ++n) {
        buf.float_slots[n] = saved[n];
        buf.float_aliases[n] = aliases[n];
        if(!reload || saved[n] < 0) continue;
        // The spill uses absolute slots, including callers of an inline unit.
        if(!sqjit_native_emit_u8(&buf,0xf2) || !sqjit_native_emit_u8(&buf,0x0f) ||
           !sqjit_native_emit_u8(&buf,0x10) || !sqjit_native_emit_u8(&buf,0x85 | ((n+2)<<3)) ||
           !sqjit_native_emit_i32(&buf,sqjit_native_slot_disp(saved[n]))) return false;
    }
    return true;
}

bool SQJitX64FloatLoops::Condition(SQInteger ip, SQJitNativeCodeBuffer &buf,
    SQJitNativeJcc condition, SQInteger *patch)
{
    auto test = _tests.find(ip);
    if(test == _tests.end() || _headers.at(test->second).slots.empty())
        return sqjit_native_emit_jcc_placeholder(&buf, condition, patch);
    SQJitX64FloatSnapshot snapshot(buf);
    // The hot body keeps the header registers. Only the exit edge spills them,
    // so the ordinary successor sees exactly the existing memory convention.
    if(!sqjit_native_emit_u8(&buf, 0x0f) ||
        !sqjit_native_emit_u8(&buf, (unsigned char)(condition ^ 1))) return false;
    SQInteger body = buf.size;
    if(!sqjit_native_emit_i32(&buf, 0) || !sqjit_native_emit_jmp_placeholder(&buf, patch)) return false;
    return snapshot.Restore(buf) && sqjit_native_patch_i32(&buf, body, buf.size - body - 4);
}

bool SQJitX64FloatLoops::Jump(SQInteger target, SQJitNativeCodeBuffer &buf, SQInteger *patch)
{
    auto found = _headers.find(target);
    if(found == _headers.end() || found->second.slots.empty())
        return sqjit_native_emit_jmp_placeholder(&buf, patch);
    if(!sqjit_native_reconcile_float_registers(&buf, found->second.slots) ||
        !sqjit_native_emit_u8(&buf, 0xe9)) return false;
    *patch = buf.size;
    return sqjit_native_emit_i32(&buf, 0);
}
