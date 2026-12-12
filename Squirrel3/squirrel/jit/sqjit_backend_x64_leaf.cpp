#include "sqpcheader.h"
#include "sqfuncproto.h"
#include "sqbytecode.h"
#include "sqjit_backend_x64_leaf.h"
#include "sqjit_backend_x64_float_loops.h"
#include <string.h>

bool sqjit_x64_inline_leaf(SQJitNativeCodeBuffer &buf, SQFunctionProto *callee,
    const SQJitLeafPlan &plan, SQInteger scratch, SQInteger target,
    const std::function<bool()> &guard, SQInteger capture_end)
{
    SQBytecodeAnalysis analysis;
    if(!analysis.Build(callee->_instructions, callee->_ninstructions, callee->_stacksize)) return false;
    std::vector<SQInteger> offsets(callee->_ninstructions + 1, -1);
    std::vector<SQJitNativeReloc> branches;
    const SQInteger temporary = scratch + SQJitLeafPlan::MAX_SLOTS;
    auto local = [&](SQInteger slot) { return scratch + slot; };
    auto copy = [&](SQInteger dst, SQInteger src, SQJitSlotKind kind) {
        if(kind == SQ_JIT_SLOT_FLOAT)
            return sqjit_native_emit_copy_float(&buf, dst, src);
        return sqjit_native_emit_mov_rax_mem(&buf, src) && sqjit_native_emit_mov_mem_rax(&buf, dst);
    };
    auto load_literal = [&](SQInteger dst, SQInteger index) {
        const SQObjectPtr &v = callee->_literals[index];
        if(sq_type(v) == OT_FLOAT) return sqjit_native_emit_mov_local_float_const(&buf, dst, _float(v));
        return sqjit_native_emit_mov_rax_imm64(&buf, _integer(v)) && sqjit_native_emit_mov_mem_rax(&buf, dst);
    };
    auto branch = [&](SQInteger patch, SQInteger ip) {
        SQJitNativeReloc r = {patch, ip}; branches.push_back(r);
    };
    // A conditional leaf with separate returns has no internal merge.
    // Its taken edge can inherit the cache at the branch. Reconcile every
    // return to the same caller layout, including the new result.
    bool split = buf.cache_floats && plan.return_kind == SQ_JIT_SLOT_FLOAT;
    int returns = 0;
    std::vector<bool> labels(callee->_ninstructions + 1, false);
    for(SQInteger ip = 0; ip < callee->_ninstructions; ++ip) {
        const SQInstruction &i = callee->_instructions[ip];
        if(!plan.instructions[ip].reachable) continue;
        if(i.op == _OP_RETURN) ++returns;
        if(i.op == _OP_JMP || i.op == _OP_JZ || i.op == _OP_JCMP) {
            const SQInteger dest = ip + 1 + i._arg1;
            if(i.op == _OP_JMP || dest <= ip || labels[dest] || analysis.facts[dest-1].fallthrough)
                split = false;
            labels[dest] = true;
        }
    }
    std::map<SQInteger, SQJitX64FloatSnapshot> taken;
    std::vector<SQInteger> retained;
    split &= returns > 1;
    if(split) {
        retained.push_back(target);
        for(auto slot : buf.float_slots) {
            if(retained.size() == SQJitNativeCodeBuffer::FLOAT_REGISTERS) break;
            const SQInteger local_slot = slot - buf.local_base;
            if(local_slot >= 0 && local_slot < scratch && local_slot != target) retained.push_back(local_slot);
        }
    }
    auto conditional = [&](SQInteger ip, SQJitNativeJcc cc, SQInteger *patch) {
        if(!split) return sqjit_native_emit_jcc_placeholder(&buf, cc, patch);
        taken.emplace(ip + 1 + callee->_instructions[ip]._arg1, SQJitX64FloatSnapshot(buf));
        return sqjit_native_emit_jcc_keep_floats(&buf, cc, patch);
    };
    SQInteger accumulator = -1, capture_operand = -1;
    for(SQInteger ip = 0; ip < callee->_ninstructions; ++ip) {
        if(split && labels[ip]) {
            const auto state = taken.find(ip);
            if(state == taken.end() || !state->second.Restore(buf)) return false;
        }
        for(SQInteger n=0; n<callee->_stacksize; ++n)
            if(!analysis.live_in[ip].test(n)) sqjit_native_discard_float_slot(&buf, local(n));
        sqjit_native_discard_float_slot(&buf, temporary);
        sqjit_native_discard_float_slot(&buf, temporary + 1);
        if(!split && labels[ip] && !sqjit_native_flush_float_cache(&buf)) return false;
        offsets[ip] = buf.size;
        const SQJitLeafPlan::Instruction &node = plan.instructions[ip];
        if(!node.reachable) continue;
        const SQInstruction &i = callee->_instructions[ip];
        const auto &in = node.incoming;
        SQInteger dst = local(i._arg0), left = local(i._arg2), right = local(i._arg1);
        // RAX still holds the last integer result only on fallthrough.
        const SQInteger previous_result = labels[ip] ? -1 : accumulator;
        accumulator = -1;
        if(capture_operand >= 0) {
            const SQInteger captured = callee->_instructions[ip - 1]._arg0;
            if(i._arg2 == captured) left = capture_operand;
            if(i._arg1 == captured) right = capture_operand;
            capture_operand = -1;
        }
        switch(i.op) {
        case _OP_LINE: accumulator = previous_result; break;
        case _OP_GETOUTER:
            // Captures have immutable native snapshots. A single integer
            // consumer can read the snapshot without copying through scratch.
            if(node.result == SQ_JIT_SLOT_INT && ip + 1 < callee->_ninstructions && !labels[ip + 1]) {
                const auto &next = callee->_instructions[ip + 1];
                const auto &facts = analysis.facts[ip + 1];
                if((next.op == _OP_ADD || next.op == _OP_SUB || next.op == _OP_MUL) &&
                    plan.instructions[ip + 1].result == SQ_JIT_SLOT_INT && facts.reads.test(i._arg0) &&
                    (facts.kills.test(i._arg0) || !analysis.live_in[ip + 2].test(i._arg0))) {
                    capture_operand = capture_end - i._arg1;
                    accumulator = previous_result;
                    break;
                }
            }
            if(node.result == SQ_JIT_SLOT_FLOAT) {
                // The snapshot is always current in memory and needs no XMM alias.
                if(!sqjit_native_emit_mov_xmm0_local_float(&buf, capture_end - i._arg1) ||
                    !sqjit_native_emit_mov_local_float_xmm0(&buf, dst)) return false;
            }
            else if(!copy(dst, capture_end - i._arg1, node.result)) return false;
            break;
        case _OP_LOADINT: case _OP_LOADBOOL:
            if(!sqjit_native_emit_mov_mem_imm32(&buf, dst,
                i.op == _OP_LOADBOOL ? i._arg1 != 0 : (SQInt32)i._arg1)) return false;
            break;
        case _OP_LOADFLOAT: {
            if(sizeof(SQFloat) != sizeof(i._arg1)) return false;
            SQFloat value; memcpy(&value, &i._arg1, sizeof(SQFloat));
            if(!sqjit_native_emit_mov_local_float_const(&buf, dst, value)) return false;
            break;
        }
        case _OP_LOAD: if(!load_literal(dst, i._arg1)) return false; break;
        case _OP_DLOAD:
            if(!load_literal(dst, i._arg1) || !load_literal(local(i._arg2), i._arg3)) return false;
            break;
        case _OP_MOVE: case _OP_DMOVE:
            if(!copy(dst, right, in[i._arg1].kind)) return false;
            if(i.op == _OP_DMOVE && !copy(local(i._arg2), local(i._arg3),
                i._arg3 == i._arg0 ? in[i._arg1].kind : in[i._arg3].kind)) return false;
            break;
        case _OP_INCL: case _OP_PINCL:
            if(!sqjit_native_emit_local_increment(&buf, i, scratch,
                in[i._arg1].kind == SQ_JIT_SLOT_FLOAT, temporary)) return false;
            break;
        case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD:
            if(node.result == SQ_JIT_SLOT_FLOAT) {
                auto float_operand = [&](SQInteger slot, SQInteger temp) {
                    if(in[slot].kind == SQ_JIT_SLOT_FLOAT) return local(slot);
                    if(!sqjit_native_emit_mov_rax_mem(&buf, local(slot)) ||
                        !sqjit_native_emit_convert_rax_float(&buf) ||
                        !sqjit_native_emit_mov_local_float_xmm0(&buf, temp)) return (SQInteger)-1;
                    return temp;
                };
                left = float_operand(i._arg2, temporary);
                right = float_operand(i._arg1, temporary + 1);
                bool consumed = left == temporary || !analysis.live_in[ip + 1].test(i._arg2);
                if(left < 0 || right < 0 || !sqjit_native_emit_float_binary(&buf,
                    (SQOpcode)i.op, dst, left, right, consumed)) return false;
            }
            else if(i.op == _OP_MOD || i.op == _OP_DIV) {
                if(in[i._arg1].constant && in[i._arg1].integer > 0) {
                    if(!sqjit_native_emit_mov_rax_mem(&buf, left) ||
                        !sqjit_native_emit_divmod_constant(&buf, in[i._arg1].integer, i.op == _OP_MOD) ||
                        !sqjit_native_emit_mov_mem_rax(&buf, dst)) return false;
                    break;
                }
                if(!sqjit_native_emit_mov_rcx_mem(&buf, right)) return false;
                // The existing x86 remainder path admits positive divisors.
                // Keep the same guard, avoiding zero and signed IDIV overflow.
                if(!sqjit_native_emit_cmp_rcx_i32(&buf, 0) ||
                    !sqjit_native_emit_setcc_rax(&buf, 0x9f) ||
                    !sqjit_native_emit_cmp_rax_i32(&buf, 1) || !guard()) return false;
                if(!sqjit_native_emit_mov_rax_mem(&buf, left) || !sqjit_native_emit_idiv_rcx(&buf) ||
                    (i.op == _OP_MOD && !sqjit_native_emit_mov_rax_rdx(&buf)) ||
                    !sqjit_native_emit_mov_mem_rax(&buf, dst)) return false;
            }
            else {
                bool immediate = in[i._arg1].constant && sqjit_native_is_int32(in[i._arg1].integer);
                SQInteger value = in[i._arg1].integer;
                if(left != previous_result && !sqjit_native_emit_mov_rax_mem(&buf, left)) return false;
                bool ok = i.op == _OP_ADD ? (immediate ? sqjit_native_emit_add_rax_i32(&buf, value) : sqjit_native_emit_add_rax_mem(&buf, right)) :
                    i.op == _OP_SUB ? (immediate ? sqjit_native_emit_sub_rax_i32(&buf, value) : sqjit_native_emit_sub_rax_mem(&buf, right)) :
                    (immediate ? sqjit_native_emit_imul_rax_i32(&buf, value) : sqjit_native_emit_imul_rax_mem(&buf, right));
                if(!ok || !sqjit_native_emit_mov_mem_rax(&buf, dst)) return false;
                accumulator = dst;
            }
            break;
        case _OP_NEG:
            if(!sqjit_native_emit_negation(&buf, dst, right, node.result == SQ_JIT_SLOT_FLOAT)) return false;
            break;
        case _OP_EQ: case _OP_NE:
            if(i._arg3) { if(!load_literal(temporary, i._arg1)) return false; right = temporary; }
            if(!sqjit_native_emit_mov_rax_mem(&buf, left) || !sqjit_native_emit_cmp_rax_mem(&buf, right) ||
                !sqjit_native_emit_setcc_rax(&buf, i.op == _OP_EQ ? 0x94 : 0x95) ||
                !sqjit_native_emit_mov_mem_rax(&buf, dst)) return false;
            break;
        case _OP_CMP: case _OP_JCMP: {
            SQJitNativeJcc condition;
            right = i.op == _OP_CMP ? right : dst;
            if(!sqjit_native_cmp_false_jcc((CmpOP)i._arg3, &condition) ||
                !sqjit_native_emit_mov_rax_mem(&buf, left) || !sqjit_native_emit_cmp_rax_mem(&buf, right)) return false;
            if(i.op == _OP_CMP) {
                if(!sqjit_native_emit_setcc_rax(&buf, (unsigned char)((condition ^ 1) + 0x10)) ||
                    !sqjit_native_emit_mov_mem_rax(&buf, dst)) return false;
            }
            else {
                SQInteger patch;
                if(!conditional(ip, condition, &patch)) return false;
                branch(patch, ip + 1 + (SQInt32)i._arg1);
            }
            break;
        }
        case _OP_JZ: {
            SQInteger patch;
            if(!sqjit_native_emit_mov_rax_mem(&buf, dst) || !sqjit_native_emit_cmp_rax_i32(&buf, 0) ||
                !conditional(ip, SQ_JIT_JCC_E, &patch)) return false;
            branch(patch, ip + 1 + (SQInt32)i._arg1); break;
        }
        case _OP_JMP: case _OP_RETURN: {
            if(i.op == _OP_RETURN) {
                if(plan.return_kind == SQ_JIT_SLOT_INT && previous_result == right) {
                    if(!sqjit_native_emit_mov_mem_rax(&buf, target)) return false;
                } else if(!copy(target, right, plan.return_kind)) return false;
                // Only the copied result escapes this inlined invocation.
                for(SQInteger n=0; n<SQJitLeafPlan::MAX_SLOTS + 2; ++n)
                    sqjit_native_discard_float_slot(&buf, local(n));
                if(split && !sqjit_native_reconcile_float_registers(&buf, retained)) return false;
                bool later = false;
                for(SQInteger n=ip+1; n<callee->_ninstructions; ++n) later |= plan.instructions[n].reachable;
                if(!later) break; // The final return falls directly into the caller.
            }
            SQInteger patch;
            if(!(split ? sqjit_native_emit_jmp_keep_floats(&buf, &patch) :
                         sqjit_native_emit_jmp_placeholder(&buf, &patch))) return false;
            branch(patch, i.op == _OP_RETURN ? callee->_ninstructions : ip + 1 + (SQInt32)i._arg1);
            break;
        }
        default: return false;
        }
    }
    bool joins_return = false;
    for(const SQJitNativeReloc &r : branches) joins_return |= r.target_ip == callee->_ninstructions;
    if(!split && joins_return && !sqjit_native_flush_float_cache(&buf)) return false;
    offsets[callee->_ninstructions] = buf.size;
    for(const SQJitNativeReloc &r : branches)
        if(!sqjit_native_patch_i32(&buf, r.patch_offset, offsets[r.target_ip] - r.patch_offset - 4)) return false;
    return true;
}
