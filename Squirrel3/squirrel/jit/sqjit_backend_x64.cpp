/*  see copyright notice in squirrel.h */
#include "sqpcheader.h"
#include "sqfuncproto.h"
#include "sqstring.h"
#include "sqvm.h"
#include "sqarray.h"
#include "sqtable.h"
#include "sqclass.h"
#include "sqclosure.h"
#include "sqjit.h"
#include "sqjit_call_window.h"
#include "sqjit_context.h"
#include "sqjit_compile_timer.h"
#include "sqjit_backend.h"
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "sqjit_platform.h"
#include "sqjit_code.h"
#include "sqjit_backend_x64_emit.h"
#include "sqjit_backend_x64_helpers.h"
#include "sqjit_backend_x64_calls.h"
#include "sqjit_backend_x64_leaf.h"
#include "sqjit_backend_x64_memory.h"
#include "sqjit_backend_x64_float_loops.h"
#include "sqbytecode.h"
#include "sqjit_typeflow.h"
#include "sqjit_write_log.h"
#include "sqjit_leaf.h"
#include "sqjit_numeric_ops.h"
#include "sqmemberslot.h"
#include "sqmembercache.h"
#include <algorithm>
#include <limits>

static SQInteger sqjit_loadint_value(const SQInstruction &inst)
{
#ifndef _SQ64
    return (SQInteger)inst._arg1;
#else
    return (SQInteger)((SQInt32)inst._arg1);
#endif
}

static bool sqjit_loadfloat_value(const SQInstruction &inst, SQFloat *value)
{
    if(!value || sizeof(SQFloat) != sizeof(SQInt32)) {
        return false;
    }
    SQInt32 bits = inst._arg1;
    memcpy(value, &bits, sizeof(bits));
    return true;
}

static bool sqjit_previous_loads_int_const(SQFunctionProto *proto, const SQBytecodeAnalysis &analysis, SQInteger ip, SQInteger reg, SQInteger *value)
{
    // Keep immediate lowering local; whole-function constants are unsafe across backedges.
    if(ip <= 0 || analysis.leaders[ip]) {
        return false;
    }
    const SQInstruction &prev = proto->_instructions[ip - 1];
    if(prev._arg0 != reg) {
        return false;
    }
    if(prev.op == _OP_LOADINT) {
        *value = sqjit_loadint_value(prev);
        return true;
    }
    if(prev.op == _OP_LOAD && prev._arg1 >= 0 && prev._arg1 < proto->_nliterals &&
        sq_type(proto->_literals[prev._arg1]) == OT_INTEGER) {
        *value = _integer(proto->_literals[prev._arg1]);
        return true;
    }
    return false;
}

template<class EnsureInt>
static bool emit_integer_divmod(SQFunctionProto *proto, const SQBytecodeAnalysis &analysis, SQInteger ip,
    SQJitNativeCodeBuffer &buf, EnsureInt &ensure_int, bool uses_write_log,
    SQJitNativeReloc *misses, SQInteger &miss_count, SQInteger observed_divisor = 0)
{
    const SQInstruction &i = proto->_instructions[ip];
    const bool remainder = i.op == _OP_MOD;
    SQInteger divisor;
    if(!ensure_int(i._arg2)) return false;
    if(sqjit_previous_loads_int_const(proto, analysis, ip, i._arg1, &divisor) && divisor > 0) {
        if(!sqjit_native_emit_mov_rax_mem(&buf, i._arg2)) return false;
        // Compact IDIV wins for remainder in helper-heavy mutation loops.
        if(remainder && uses_write_log) {
            if(!sqjit_native_emit_mov_rcx_imm64(&buf,divisor) ||
                !sqjit_native_emit_idiv_rcx(&buf) || !sqjit_native_emit_mov_rax_rdx(&buf)) return false;
        } else if(!sqjit_native_emit_divmod_constant(&buf, divisor, remainder)) return false;
    } else {
        // Materializing the divisor can use RAX. Reload the dividend last.
        if(!ensure_int(i._arg1) || !sqjit_native_emit_mov_rax_mem(&buf, i._arg2) ||
            !sqjit_native_emit_mov_rcx_mem(&buf, i._arg1)) return false;
        // A loop-invariant power-of-two length often serves as a wrap
        // boundary. Check the actual operands before using a mask. Another
        // invocation may change the length or start at a negative index.
        SQInteger done = -1;
        if(remainder && observed_divisor > 0 && observed_divisor <= INT32_MAX &&
           !(observed_divisor & (observed_divisor-1))) {
            const SQInteger mask = observed_divisor - 1;
            SQInteger different, negative;
            if(!sqjit_native_emit_cmp_rcx_i32(&buf, observed_divisor) ||
               !sqjit_native_emit_jcc_keep_floats(&buf, SQ_JIT_JCC_NE, &different) ||
               !sqjit_native_emit_test_rax_rax(&buf) ||
               !sqjit_native_emit_jcc_keep_floats(&buf, SQ_JIT_JCC_L, &negative) ||
               !sqjit_native_emit_bitwise_rax(&buf, BW_AND, 0, &mask) ||
               !sqjit_native_emit_jmp_keep_floats(&buf, &done) ||
               !sqjit_native_patch_i32(&buf, different, buf.size - different - 4) ||
               !sqjit_native_patch_i32(&buf, negative, buf.size - negative - 4)) return false;
        }
        // IDIV faults on zero and on INT64_MIN / -1. Replay both divisors
        // in the VM, which distinguishes overflow from a zero remainder.
        for(SQInteger unsafe : {0,-1}) {
            SQInteger patch;
            if(!sqjit_native_emit_cmp_rcx_i32(&buf, unsafe) ||
                !sqjit_native_emit_jcc_keep_floats(&buf, SQ_JIT_JCC_E, &patch) ||
                !sqjit_native_record_reloc(misses,&miss_count,MAX_FUNC_STACKSIZE+512,patch,-1)) return false;
        }
        if(!sqjit_native_emit_idiv_rcx(&buf) || (remainder && !sqjit_native_emit_mov_rax_rdx(&buf))) return false;
        if(done >= 0 && !sqjit_native_patch_i32(&buf, done, buf.size - done - 4)) return false;
    }
    return sqjit_native_emit_mov_mem_rax(&buf,i._arg0);
}

static SQObjectType sqjit_observed_outer_value_type(SQClosure *closure, SQInteger outer_index)
{
    SQObjectPtr *value = sqjit_outer_value_ptr(closure, outer_index);
    return value ? sq_type(*value) : OT_NULL;
}

static bool sqjit_next_consumes_load_as_immediate(SQFunctionProto *proto, const SQBytecodeAnalysis &analysis, SQInteger ip, SQInteger reg, SQInteger last)
{
    if(!proto || ip >= last || ip + 1 >= proto->_ninstructions || analysis.leaders[ip + 1]) {
        return false;
    }

    const SQInstruction &next = proto->_instructions[ip + 1];
    // JCMP materializes the bound on its common path, even when a successor
    // reads it. A jump directly to JCMP must retain its incoming operands.
    if(next.op == _OP_JCMP && proto->_instructions[ip].op == _OP_LOADINT)
        return next._arg0 == reg && next._arg2 != reg;
    if(ip + 2 < proto->_ninstructions && next._arg0 != reg && analysis.live_in[ip + 2].test(reg)) {
        return false;
    }
    switch(next.op) {
        case _OP_ADD:
        case _OP_MUL:
            return next._arg1 == reg || next._arg2 == reg;
        case _OP_SUB:
        case _OP_MOD:
        case _OP_BITW:
            return next._arg1 == reg;
        default:
            return false;
    }
}


template<class EnsureInt, class EnsureFloat>
static bool emit_numeric_negation(SQJitNativeCodeBuffer &buf, const SQInstruction &inst,
    SQJitSlotState *slots, bool floating, bool loop, EnsureInt &ensure_int, EnsureFloat &ensure_float)
{
    const SQInteger dst = inst._arg0, src = inst._arg1;
    if(!(floating ? ensure_float(src) : ensure_int(src)) ||
        !sqjit_native_emit_negation(&buf, dst, src, floating)) return false;
    slots[dst].entry_loaded = slots[dst].entry_loaded || slots[src].entry_loaded;
    slots[dst].MarkScalar(floating ? SQ_JIT_SLOT_FLOAT : SQ_JIT_SLOT_INT, loop);
    return true;
}

template<class EnsureInt, class EnsureFloat>
static bool emit_local_increment(SQJitNativeCodeBuffer &buf, const SQInstruction &inst,
    SQJitSlotState *slots, SQInteger scratch, bool floating, bool loop,
    EnsureInt &ensure_int, EnsureFloat &ensure_float)
{
    if(!(floating ? ensure_float(inst._arg1) : ensure_int(inst._arg1)) ||
        !sqjit_native_emit_local_increment(&buf, inst, 0, floating, scratch)) return false;
    const SQJitSlotKind kind = floating ? SQ_JIT_SLOT_FLOAT : SQ_JIT_SLOT_INT;
    SQJitSlotState &counter = slots[inst._arg1];
    if(inst.op == _OP_PINCL && inst._arg0 != 0xff && inst._arg0 != inst._arg1) {
        SQJitSlotState &result = slots[inst._arg0];
        result.MarkScalar(kind, loop);
        result.entry_loaded |= counter.entry_loaded;
        if(!loop && counter.known_const) {
            result.known_const = true;
            result.const_value = counter.const_value;
            result.float_const_value = counter.float_const_value;
        }
    }
    counter.MarkScalar(kind, loop);
    counter.entry_loaded |= loop;
    return true;
}

template<class EnsureInt>
static bool emit_integer_bitwise(SQFunctionProto *proto, const SQBytecodeAnalysis &analysis,
    SQInteger ip, SQJitNativeCodeBuffer &buf, EnsureInt &ensure_int)
{
    const SQInstruction &inst = proto->_instructions[ip];
    if(inst.op == _OP_BWNOT) {
        return ensure_int(inst._arg1) && sqjit_native_emit_mov_rax_mem(&buf, inst._arg1) &&
            sqjit_native_emit_not_rax(&buf) && sqjit_native_emit_mov_mem_rax(&buf, inst._arg0);
    }
    SQInteger value;
    const bool immediate = sqjit_previous_loads_int_const(proto, analysis, ip, inst._arg1, &value);
    return ensure_int(inst._arg2) && (immediate || ensure_int(inst._arg1)) &&
        sqjit_native_emit_mov_rax_mem(&buf, inst._arg2) &&
        sqjit_native_emit_bitwise_rax(&buf, inst._arg3, inst._arg1, immediate ? &value : nullptr) &&
        sqjit_native_emit_mov_mem_rax(&buf, inst._arg0);
}

template<class IsFloat, class FloatOperand, class EnsureInt>
static bool emit_numeric_comparison(SQJitNativeCodeBuffer &buf, CmpOP op,
    SQInteger left, SQInteger right, SQInteger scratch, const SQJitSlotState *slots,
    IsFloat &is_float, FloatOperand &float_operand, EnsureInt &ensure_int, SQJitNativeJcc &on_false)
{
    const bool lf = is_float(left), rf = is_float(right);
    if(!lf && !rf) return sqjit_native_cmp_false_jcc(op, &on_false) &&
        ensure_int(left) && ensure_int(right) && sqjit_native_emit_mov_rax_mem(&buf, left) &&
        sqjit_native_emit_cmp_rax_mem(&buf, right);

    // With a normal literal, numerical equality implies identical bits, even
    // when the host flushes subnormal inputs to zero. Inspect bits so the
    // compiler never performs floating arithmetic on a signaling NaN literal.
    auto ordinary_constant = [&](SQInteger slot) {
        if(slots[slot].kind != SQ_JIT_SLOT_FLOAT || !slots[slot].known_const) return false;
        uint64_t bits;
        static_assert(sizeof(bits) == sizeof(SQFloat), "x64 uses binary64");
        memcpy(&bits, &slots[slot].float_const_value, sizeof(bits));
        const uint64_t exponent = (bits >> 52) & 0x7ff;
        return exponent > 0 && exponent < 0x7ff;
    };
    bool identity = lf && rf && !ordinary_constant(left) && !ordinary_constant(right);
    SQInteger lhs = float_operand(left, scratch);
    SQInteger rhs = float_operand(right, scratch + 1);
    return lhs >= 0 && rhs >= 0 && sqjit_native_emit_float_compare(&buf, op, lhs, rhs, identity, &on_false);
}

template<class IsFloat, class FloatOperand, class EnsureInt>
static bool emit_predicate(const SQInstruction &inst, SQJitNativeCodeBuffer &buf,
    SQInteger scratch, const SQJitSlotState *slots, IsFloat &is_float, FloatOperand &float_operand,
    EnsureInt &ensure_int)
{
    SQJitNativeJcc on_false = SQ_JIT_JCC_NE;
    if(inst.op == _OP_CMP) {
        if(!emit_numeric_comparison(buf, (CmpOP)inst._arg3, inst._arg2, inst._arg1, scratch,
            slots, is_float, float_operand, ensure_int, on_false)) return false;
    } else if((slots[inst._arg1].kind != SQ_JIT_SLOT_BOOL && !ensure_int(inst._arg1)) ||
        !sqjit_native_emit_mov_rax_mem(&buf, inst._arg1) || !sqjit_native_emit_test_rax_rax(&buf)) return false;
    return sqjit_native_emit_setcc_rax(&buf, (on_false ^ 1) + 0x10) &&
        sqjit_native_emit_mov_mem_rax(&buf, inst._arg0);
}

// A successful numeric JCMP leaves a non-owning temporary on both edges.
// Track that fact through scalar bytecodes, including backward jumps.
class ComparisonTemps {
public:
    ComparisonTemps(SQFunctionProto *proto, const SQBytecodeAnalysis &analysis,
        SQInteger first, SQInteger entry, SQInteger last, SQInteger callback, bool original = true)
    {
        if(!original || std::none_of(proto->_instructions + first, proto->_instructions + last + 1,
            [](const SQInstruction &i) { return i.op == _OP_JCMP; })) return;
        fast_entry.assign(proto->_ninstructions, -1);
        incoming.assign(proto->_ninstructions, Unreachable);
        std::vector<SQInteger> work;
        auto visit = [&](SQInteger ip, State state) {
            if(ip >= first && ip <= last && incoming[ip] < state) {
                incoming[ip] = state;
                work.push_back(ip);
            }
        };
        visit(first, MaybeOwning);
        visit(entry, MaybeOwning);
        while(!work.empty()) {
            const SQInteger ip = work.back();
            work.pop_back();
            State state = incoming[ip];
            switch(proto->_instructions[ip].op) {
            case _OP_JCMP: state = ScalarOnly; break;
            case _OP_CALL: case _OP_TAILCALL:
                // An invariant callback is guarded at entry and inlined from
                // a scalar leaf plan. It cannot introduce an owning temporary.
                if(proto->_instructions[ip]._arg1 != callback) state = MaybeOwning;
                break;
            case _OP_LINE: case _OP_LOAD: case _OP_LOADINT: case _OP_LOADFLOAT: case _OP_LOADBOOL: case _OP_DLOAD:
            case _OP_MOVE: case _OP_DMOVE: case _OP_ADD: case _OP_SUB: case _OP_DIV: case _OP_MUL:
            case _OP_MOD: case _OP_BITW: case _OP_BWNOT: case _OP_INCL: case _OP_PINCL: case _OP_NEG:
            case _OP_CMP: case _OP_EQ: case _OP_NE: case _OP_NOT: case _OP_AND: case _OP_OR:
            case _OP_JMP: case _OP_JZ: break;
            default: state = MaybeOwning; break;
            }
            const auto &facts = analysis.facts[ip];
            if(facts.fallthrough) visit(ip + 1, state);
            visit(facts.target, state);
        }
    }
    bool HasBranches() const { return !incoming.empty(); }
    bool Scalar(SQInteger ip) const { return HasBranches() && incoming[ip] == ScalarOnly; }
    SQInteger Backedge(SQInteger ip, SQInteger target) const {
        return target >= 0 && target < ip && Scalar(ip) ? fast_entry[target] : -1;
    }
    void RecordFastEntry(SQInteger ip, SQInteger offset, bool deferred_prefix) {
        fast_entry[ip] = offset;
        if(deferred_prefix) fast_entry[ip - 1] = offset;
    }
private:
    // A scalar backedge may skip publication. Any deferred literal must
    // still be materialized at this offset for both comparison successors.
    std::vector<SQInteger> fast_entry;
    enum State : unsigned char { Unreachable, ScalarOnly, MaybeOwning };
    std::vector<State> incoming;
};

// A raw entry without a VM has no temporary. The sentinel lets its integer
// comparisons take the same non-owning fast path as a regular activation.
static const SQObjectType *init_comparison_log(SQInteger *slot, void *storage, SQJitContext *ctx)
{
    static const SQObjectType empty = OT_NULL;
    // A comparison-only region allocates its journal on the first actual
    // publication. Heap updates still need an active journal from entry.
    if(storage) sqjit_write_log_init_frame(slot, storage, ctx);
    else *slot = 0;
    return ctx->active_vm ? &ctx->active_vm->temp_reg._type : &empty;
}

struct NativeJournalFrame {
    bool eager;
    SQInteger slot, storage, temp_type;

    bool Open(SQJitNativeCodeBuffer &buf, SQJitContext &ctx) const {
        if(!eager && temp_type < 0) return true;
        return sqjit_native_emit_lea_rdi_mem(&buf, slot) &&
            (eager ? sqjit_native_emit_lea_rsi_mem(&buf, storage) : sqjit_native_emit_mov_rsi_i64(&buf, 0)) &&
            sqjit_native_emit_mov_rdx_i64(&buf, (SQInteger)(intptr_t)&ctx) &&
            sqjit_native_emit_mov_rax_ptr(&buf, temp_type >= 0 ? (const void *)init_comparison_log :
                (const void *)sqjit_write_log_init_frame) && sqjit_native_emit_call_rax(&buf) &&
            (temp_type < 0 || sqjit_native_emit_mov_local_mem_rax(&buf, temp_type));
    }

    bool Close(SQJitNativeCodeBuffer &buf, bool rollback) const {
        if(!eager && temp_type < 0) return true;
        SQInteger skip = -1;
        if(!eager && (!sqjit_native_emit_mov_rax_mem(&buf, slot) || !sqjit_native_emit_test_rax_rax(&buf) ||
            !sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_E, &skip))) return false;
        return sqjit_native_emit_lea_rdi_mem(&buf, slot) &&
            sqjit_native_emit_mov_rax_ptr(&buf, rollback ? (const void *)sqjit_helper_write_log_rollback :
                (const void *)sqjit_helper_write_log_commit) && sqjit_native_emit_call_rax(&buf) &&
            (skip < 0 || sqjit_native_patch_i32(&buf, skip, buf.size - skip - 4));
    }
};

// Return a negative status on a replayable miss, otherwise the Boolean.
static SQInteger publish_condition(SQInteger condition, SQJitContext *ctx, SQInteger *slot, void *storage)
{
    if(ctx->active_vm) {
        if(!*slot) {
            if(ctx->active_logs) return -1;
            sqjit_write_log_init_frame(slot, storage, ctx);
        }
        auto *log = (SQJitWriteLog *)(intptr_t)*slot;
        if(log->HasParent() || !log->PublishStackWrite(&ctx->active_vm->temp_reg,
            SQObjectPtr(condition != 0), false)) return -1;
    }
    return condition;
}

static bool emit_condition_write(SQJitNativeCodeBuffer &buf, SQJitContext &ctx,
    const NativeJournalFrame &journal, SQJitNativeJcc &on_false, SQJitNativeReloc *misses, SQInteger &count)
{
    SQInteger miss;
    if(!sqjit_native_emit_setcc_rax(&buf, (on_false ^ 1) + 0x10) ||
        !sqjit_native_emit_u8(&buf, 0x48) || !sqjit_native_emit_u8(&buf, 0x89) ||
        !sqjit_native_emit_u8(&buf, 0xc7) || // mov rdi,rax
        !sqjit_native_emit_mov_rsi_i64(&buf, (SQInteger)(intptr_t)&ctx) ||
        !sqjit_native_emit_lea_rdx_mem(&buf, journal.slot) || !sqjit_native_emit_lea_rcx_mem(&buf, journal.storage) ||
        !sqjit_native_emit_mov_rax_ptr(&buf, (const void *)publish_condition) ||
        !sqjit_native_emit_call_rax(&buf) || !sqjit_native_emit_cmp_rax_i32(&buf, 0) ||
        !sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_L, &miss) ||
        !sqjit_native_record_reloc(misses, &count, MAX_FUNC_STACKSIZE + 512, miss, -1)) return false;
    on_false = SQ_JIT_JCC_E;
    return sqjit_native_emit_test_rax_rax(&buf);
}

template<class IsFloat, class FloatOperand, class EnsureInt>
static bool emit_comparison_branch(const SQInstruction &inst, SQJitNativeCodeBuffer &buf,
    SQJitContext &ctx, SQInteger scratch, const NativeJournalFrame &journal, const SQJitSlotState *slots,
    IsFloat &is_float, FloatOperand &float_operand, EnsureInt &ensure_int, SQJitNativeJcc &jcc,
    SQJitNativeReloc *misses, SQInteger &count, ComparisonTemps &temps, SQInteger ip, const std::vector<SQInteger> &offsets)
{
    const SQInteger left = inst._arg2, right = inst._arg0;
    CmpOP op = (CmpOP)inst._arg3;
    const bool floating = is_float(left) || is_float(right);
    if(!floating && temps.Scalar(ip)) return emit_numeric_comparison(buf, op, left, right, scratch, slots,
        is_float, float_operand, ensure_int, jcc);
    if(journal.temp_type < 0 || floating) {
        return emit_numeric_comparison(buf, op, left, right, scratch, slots, is_float, float_operand, ensure_int, jcc) &&
            (journal.temp_type < 0 || emit_condition_write(buf, ctx, journal, jcc, misses, count));
    }

    // The VM normally leaves integer JCMP's temporary untouched. Branch
    // around the entire publication so the hot comparison feeds Jcc directly.
    const bool immediate = slots[right].kind == SQ_JIT_SLOT_INT && slots[right].known_const &&
        !slots[right].int_materialized && sqjit_native_is_int32(slots[right].const_value);
    if(!ensure_int(left) || (!immediate && !ensure_int(right))) return false;
    const bool ready_at_entry = buf.size == offsets[ip];
    if(!sqjit_native_emit_mov_rcx_mem(&buf, journal.temp_type) ||
        !sqjit_native_emit_u8(&buf, 0xf7) || !sqjit_native_emit_u8(&buf, 0x01) ||
        !sqjit_native_emit_i32(&buf, SQOBJECT_REF_COUNTED) ||
        !sqjit_native_emit_u8(&buf, 0x0f) || !sqjit_native_emit_u8(&buf, SQ_JIT_JCC_E)) return false;
    SQInteger skip = buf.size;
    // The cold helper spills all cached floats. Reload those registers before
    // the paths join, preserving every alias that the hot path kept in XMM.
    SQInteger saved[SQJitNativeCodeBuffer::FLOAT_REGISTERS];
    std::vector<SQInteger> aliases[SQJitNativeCodeBuffer::FLOAT_REGISTERS];
    for(int n = 0; n < SQJitNativeCodeBuffer::FLOAT_REGISTERS; ++n) { saved[n] = buf.float_slots[n]; aliases[n] = buf.float_aliases[n]; }
    auto compare = [&]() {
        return sqjit_native_cmp_false_jcc(op, &jcc) && sqjit_native_emit_mov_rax_mem(&buf, left) &&
            (immediate ? sqjit_native_emit_cmp_rax_i32(&buf, slots[right].const_value) :
                sqjit_native_emit_cmp_rax_mem(&buf, right));
    };
    if(!sqjit_native_emit_i32(&buf, 0) || !compare() || !emit_condition_write(buf, ctx, journal, jcc, misses, count))
        return false;
    for(int n = 0; n < SQJitNativeCodeBuffer::FLOAT_REGISTERS; ++n) {
        if(saved[n] < 0) continue;
        if(!sqjit_native_emit_u8(&buf, 0xf2) || !sqjit_native_emit_u8(&buf, 0x0f) ||
            !sqjit_native_emit_u8(&buf, 0x10) || !sqjit_native_emit_u8(&buf, 0x85 | ((n + 2) << 3)) ||
            !sqjit_native_emit_rbp_disp32(&buf, saved[n])) return false;
        buf.float_slots[n] = saved[n];
        buf.float_aliases[n].swap(aliases[n]);
    }
    if(ready_at_entry) temps.RecordFastEntry(ip, buf.size, immediate && ip > 0 && offsets[ip - 1] == offsets[ip]);
    return sqjit_native_patch_i32(&buf, skip, buf.size - skip - 4) &&
        (!immediate || ensure_int(right)) && compare();
}

// Assign the three callee-saved value registers to the most-used scalar
// slots. Slot identity stays stable across branches, guards and helper calls.
static void assign_scalar_registers(SQFunctionProto *proto, SQObjectPtr *entry,
    const SQBytecodeAnalysis &analysis, SQJitNativeCodeBuffer &buf)
{
    SQInteger scores[MAX_FUNC_STACKSIZE] = {};
    SQSlotSet scalar, excluded;
    for(SQInteger n = 1; n < proto->_nparameters; ++n) {
        if(sq_type(entry[n]) == OT_INTEGER || sq_type(entry[n]) == OT_BOOL) scalar.set(n);
        else excluded.set(n);
    }
    std::vector<bool> hot(proto->_ninstructions, false);
    for(SQInteger ip = 0; ip < proto->_ninstructions; ++ip) {
        SQInteger target = analysis.facts[ip].target;
        if(target >= 0 && target <= ip)
            for(SQInteger n = target; n <= ip; ++n) hot[n] = true;
    }
    for(SQInteger ip = 0; ip < proto->_ninstructions; ++ip) {
        const SQInstruction &i = proto->_instructions[ip];
        const SQBytecodeFacts &f = analysis.facts[ip];
        if(i.op == _OP_LOADINT || i.op == _OP_LOADBOOL || i.op == _OP_INCL || i.op == _OP_PINCL ||
            i.op == _OP_ADD || i.op == _OP_SUB || i.op == _OP_MUL || i.op == _OP_MOD ||
            i.op == _OP_BITW || i.op == _OP_BWNOT || i.op == _OP_EQ || i.op == _OP_NE)
            scalar |= f.writes;
        if(i.op == _OP_LOADFLOAT || i.op == _OP_NEWOBJ || i.op == _OP_CALL || i.op == _OP_TAILCALL)
            excluded |= f.writes;
        // All cells of a dynamically indexed range must reside in memory.
        if(i.op == SQJIT_OP_CELL_GET || i.op == SQJIT_OP_CELL_SET)
            for(SQInteger n=i._arg2;n<i._arg2+i._arg3;++n) excluded.set(n);
        for(SQInteger n = 1; n < proto->_stacksize; ++n)
            scores[n] += (hot[ip] ? 8 : 1) * (2 * f.reads.test(n) + f.writes.test(n));
    }
    for(int reg = 0; reg < 3; ++reg) {
        SQInteger best = -1;
        for(SQInteger n = 1; n < proto->_stacksize; ++n)
            if(scalar.test(n) && !excluded.test(n) && (best < 0 || scores[n] > scores[best])) best = n;
        buf.pinned_slots[reg] = best;
        if(best >= 0) excluded.set(best);
    }
}

// A private scalar body never publishes intermediates to the VM. Restrict
// the larger register set to opcodes that cannot issue a host call. RAX,
// RCX, RDX and R8 are scratch (including constant division), R12/R13 hold
// the output and input pointers. The prologue preserves RSI/RDI on Win64.
static bool allocate_integer_registers(SQFunctionProto *p, SQObjectPtr *entry,
    const SQBytecodeAnalysis &a, SQJitNativeCodeBuffer &buf)
{
    SQSlotSet cells;
    for(SQInteger n=1; n<p->_nparameters; ++n)
        if(sq_type(entry[n]) != OT_INTEGER) return false;
    auto integer_literal = [&](SQInteger n) {
        return n >= 0 && n < p->_nliterals && sq_type(p->_literals[n]) == OT_INTEGER;
    };
    for(SQInteger ip=0; ip<p->_ninstructions; ++ip) {
        const auto &i = p->_instructions[ip];
        switch(i.op) {
        case _OP_LOAD: case _OP_DLOAD:
            if(!integer_literal(i._arg1) || (i.op == _OP_DLOAD && !integer_literal(i._arg3))) return false;
            break;
        case SQJIT_OP_CELL_GET: case SQJIT_OP_CELL_SET:
            for(SQInteger n=i._arg2; n<i._arg2+i._arg3; ++n) cells.set(n);
            break;
        case _OP_LOADINT: case _OP_LOADBOOL: case _OP_MOVE: case _OP_DMOVE:
        case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD:
        case _OP_INCL: case _OP_PINCL: case _OP_NEG: case _OP_BITW: case _OP_BWNOT:
        case _OP_CMP: case _OP_JCMP: case _OP_JMP: case _OP_JZ: case _OP_NOT:
        case _OP_EQ: case _OP_NE: case _OP_AND: case _OP_OR: case _OP_THROW: case _OP_RETURN:
            break;
        default: return false;
        }
    }
    std::vector<SQSlotSet> conflicts(p->_stacksize);
    // Parameter guards run together in the prologue, including parameters
    // that are overwritten before their first bytecode read.
    for(SQInteger n=1; n<p->_nparameters; ++n)
        for(SQInteger k=1; k<p->_nparameters; ++k) conflicts[n].set(k);
    std::vector<int> score(p->_stacksize);
    std::vector<int> depth(p->_ninstructions+1);
    for(SQInteger ip=0; ip<p->_ninstructions; ++ip) {
        const auto target = a.facts[ip].target;
        if(target >= 0 && target <= ip) { ++depth[target]; --depth[ip+1]; }
    }
    int level = 0;
    for(SQInteger ip=0; ip<p->_ninstructions; ++ip) {
        level += depth[ip];
        const auto &f = a.facts[ip];
        // A dead write still clobbers its register. Paired instructions
        // must preserve the second source across the first assignment.
        SQSlotSet after = f.writes;
        if(f.fallthrough) after |= a.live_in[ip+1];
        if(f.target >= 0) after |= a.live_in[f.target];
        if(f.writes.count() > 1 || p->_instructions[ip].op == _OP_DMOVE) after |= f.reads;
        for(SQInteger n=1; n<p->_stacksize; ++n) {
            if(a.live_in[ip].test(n)) conflicts[n] |= a.live_in[ip];
            if(after.test(n)) conflicts[n] |= after;
            score[n] += (2*f.reads.test(n) + f.writes.test(n)) * (1 << std::min(3*level, 12));
        }
    }
    std::vector<SQInteger> order;
    for(SQInteger n=1; n<p->_stacksize; ++n)
        if(score[n] && !cells.test(n)) order.push_back(n);
    std::stable_sort(order.begin(), order.end(), [&](SQInteger x, SQInteger y) { return score[x] > score[y]; });
    buf.integer_registers.assign(p->_stacksize, -1);
    SQSlotSet assigned[16];
    for(auto n : order) {
        for(int reg : {3,6,7,9,10,11,14,15}) {
            if((conflicts[n] & assigned[reg]).any()) continue;
            buf.integer_registers[n] = reg;
            assigned[reg].set(n);
            break;
        }
    }
    return true;
}

#include "sqjit_backend_x64_select.inc"
#include "sqjit_backend_x64_self.inc"
#include "sqjit_backend_x64_baseline.inc"

#include "sqjit_backend_x64_float_method.inc"

// A borrowed heap result is still rooted by the VM or by this transaction.
// Preserve the displaced reference through all subsequent exit publications.
template<class T>
static SQInteger publish_loop_reference(SQJitWriteLog *log, SQObjectPtr *stack, SQInteger n, T *value)
{
    SQObjectPtr replacement(value);
    if(sq_type(stack[n]) == sq_type(replacement) && _rawval(stack[n]) == _rawval(replacement))
        return SQ_JIT_NATIVE_RETURNED;
    return log && !log->HasParent() && log->PublishStackWrite(&stack[n], replacement, false)
        ? SQ_JIT_NATIVE_RETURNED : SQ_JIT_NATIVE_GUARD_FAILED;
}

// test dword [r13+slot.type], SQOBJECT_REF_COUNTED
static bool test_stack_owner(SQJitNativeCodeBuffer &buf, SQInteger slot)
{
    return sqjit_native_emit_u8(&buf, 0x41) && sqjit_native_emit_u8(&buf, 0xf7) &&
        sqjit_native_emit_u8(&buf, 0x85) && sqjit_native_emit_i32(&buf, sqjit_native_stack_type_disp(slot)) &&
        sqjit_native_emit_i32(&buf, SQOBJECT_REF_COUNTED);
}

// PREPCALLK leaves its receiver in the call window after an interpreted
// iteration. Repeating that same assignment has no ownership effect.
static SQInteger same_loop_receiver(SQObjectPtr *stack, SQInteger slot)
{
    if(!ISREFCOUNTED(sq_type(stack[slot]))) return SQ_JIT_NATIVE_RETURNED;
    if(sq_type(stack[slot]) == OT_ARRAY && sq_type(stack[0]) == OT_ARRAY &&
       _array(stack[slot]) == _array(stack[0])) return SQ_JIT_NATIVE_RETURNED;
    return sq_type(stack[slot]) == OT_TABLE && sq_type(stack[0]) == OT_TABLE &&
        _table(stack[slot]) == _table(stack[0]) ? SQ_JIT_NATIVE_RETURNED : SQ_JIT_NATIVE_GUARD_FAILED;
}

// Native scalar/borrowed locals do not publish VM stack assignments. Guard
// every potentially displaced entry owner before executing any native effect.
// Testing only its warmup type, or counting aliases independently, is unsound.
static bool emit_shadow_write_guards(SQFunctionProto *proto,
    const SQBytecodeAnalysis &analysis, SQInteger first, SQInteger last,
    SQInteger stack_slots, SQJitNativeCodeBuffer &buf,
    std::vector<SQInteger> &misses, const SQSlotSet &private_slots = {}, const SQSlotSet &canonical = {},
    const SQSlotSet &receivers = {})
{
    SQSlotSet written;
    bool getter = false;
    for(SQInteger ip = first; ip <= last; ++ip) {
        written |= analysis.facts[ip].writes;
        const SQOpcode op = (SQOpcode)proto->_instructions[ip].op;
        getter |= op == _OP_GET || op == _OP_GETK;
    }
    for(SQInteger slot = -1; slot < stack_slots; ++slot) {
        if(slot < 0 ? !getter : !written.test(slot) || canonical.test(slot)) continue;
        SQInteger patch;
        if(slot >= 0 && receivers.test(slot)) {
            if(!sqjit_native_emit_mov_rdi_r13(&buf) || !sqjit_native_emit_mov_rsi_i64(&buf, slot) ||
               !sqjit_native_emit_mov_rax_ptr(&buf, (const void *)same_loop_receiver) ||
               !sqjit_native_emit_call_rax(&buf) || !sqjit_native_emit_cmp_rax_i32(&buf, SQ_JIT_NATIVE_RETURNED)) return false;
        }
        else if(slot >= 0 && private_slots.test(slot)) {
            if(!test_stack_owner(buf, slot)) return false;
        }
        else if(!sqjit_native_emit_mov_rdi_r13(&buf) ||
            !sqjit_native_emit_mov_rsi_i64(&buf, slot) ||
            !sqjit_native_emit_mov_rdx_i64(&buf, (SQInteger)(intptr_t)&sqjit_context(proto->_sharedstate)) ||
            !sqjit_native_emit_mov_rax_ptr(&buf, (const void *)sqjit_helper_shadow_write_safe) ||
            !sqjit_native_emit_call_rax(&buf) ||
            !sqjit_native_emit_cmp_rax_i32(&buf, SQ_JIT_NATIVE_RETURNED)) return false;
        if(!sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_NE, &patch)) return false;
        misses.push_back(patch);
    }
    return true;
}

static bool unused_callback_receiver(SQFunctionProto *proto, const SQBytecodeAnalysis &analysis,
    SQInteger ip, SQInteger last, SQInteger parameter)
{
    const SQInstruction &move = proto->_instructions[ip];
    if(parameter < 0 || move._arg1 != 0 || (move.op != _OP_MOVE && move.op != _OP_DMOVE)) return false;
    if(move.op == _OP_DMOVE && (move._arg0 == move._arg3 || move._arg0 == move._arg2)) return false;
    // A leaf never reads "this". Elide its temporary only when the very call
    // that consumes the receiver overwrites it and no other path can see it.
    for(++ip; ip <= last && !analysis.leaders[ip]; ++ip) {
        const SQInstruction &i = proto->_instructions[ip];
        if((i.op == _OP_CALL || i.op == _OP_TAILCALL) && i._arg1 == parameter &&
            i._arg2 == move._arg0 && i._arg0 == i._arg2)
            return true;
        const SQBytecodeFacts &f = analysis.facts[ip];
        if(!f.fallthrough || f.target >= 0 || f.reads.test(move._arg0) || f.writes.test(move._arg0)) break;
    }
    return false;
}

#include "sqjit_backend_x64_arena.inc"
#include "sqjit_backend_x64_initializer.inc"
#include "sqjit_backend_x64_factory.inc"
#include "sqjit_record_loop.inc"
#include "sqjit_graph_loop.inc"
#include "sqjit_counted_loop.inc"

static bool compile_proto(SQFunctionProto *proto, SQObjectPtr *entry_stack,
    SQClosure *closure, SQJitNative *native, SQJitCompileAttempt &attempt)
{
    if(!proto || !entry_stack || !native || proto->_nparameters < 1 ||
        proto->_stacksize <= 0 || proto->_stacksize > MAX_FUNC_STACKSIZE ||
        proto->_nparameters > proto->_stacksize || proto->_ninstructions <= 0) {
        return attempt.Reject(-1, SQ_JIT_REJECT_INVALID_BYTECODE, "invalid compilation input or function bounds");
    }
    if(proto->_varparams || proto->_ndefaultparams != 0 || proto->_bgenerator ||
        proto->_ninstructions > (native->_scalarized ? 2048 : 512)) {
        return attempt.Reject(-1, SQ_JIT_REJECT_OTHER, "unsupported function shape or instruction limit");
    }

    SQBytecodeAnalysis analysis;
    if(!analysis.Build(proto->_instructions, proto->_ninstructions, proto->_stacksize))
        return attempt.Reject(-1, SQ_JIT_REJECT_INVALID_BYTECODE, "invalid bytecode operands or control flow");

    std::vector<SQInteger> ip_to_offset(proto->_ninstructions + 1, -1);
    SQJitNativeReloc relocs[512];
    SQInteger nrelocs = 0;
    SQJitNativeReloc guard_fail_relocs[MAX_FUNC_STACKSIZE + 512];
    SQInteger nguard_fail_relocs = 0;
    SQJitTypeFlow typeflow(analysis, 0, proto->_ninstructions - 1, proto->_stacksize);
    // Scalar locals, borrowed member results and inlined leaf arguments live
    // in the native frame, not the VM stack. Only physical owner publication
    // needs to fit the caller's live VM frame on a frameless direct call.
    SQInteger stack_live_slots = 0;
    SQJitSlotState slots[MAX_FUNC_STACKSIZE];

    SQJitNativeCodeBuffer buf;
    std::vector<SQObjectPtr> dependencies;
    buf.size = 0;
    buf.pool_floats = true;
    bool recursive = false;
    for(SQInteger ip=0;ip<proto->_ninstructions;++ip)
        recursive |= proto->_instructions[ip].op == SQJIT_OP_SELF_CALL;
    if(recursive && (!native->_scalarized || !SelfCalls::eligible(proto,analysis))) return false;
    // The private calling convention fixes slots 1..3 in R14/R15/RBX.
    if(!recursive && !(native->_scalarized && allocate_integer_registers(proto, entry_stack, analysis, buf)))
        assign_scalar_registers(proto, entry_stack, analysis, buf);
    SelfCalls self(buf,proto->_nparameters);

    bool uses_write_log = false, checked_store_result = false;
    for(SQInteger ip = 0; ip < proto->_ninstructions; ++ip) {
        const SQInstruction &i = proto->_instructions[ip];
        if(i.op == _OP_SET || i.op == _OP_COMPARITH || i.op == _OP_PREPCALL) {
            uses_write_log = true;
            if(i.op == _OP_SET && i._arg0 != 0xff) { checked_store_result = true; break; }
        }
    }

    // Reserved slots must stay outside the emitter's pinned slots 1..3.
    const SQInteger closure_slot = proto->_stacksize > 3 ? proto->_stacksize : 4;
    const SQInteger write_log_slot = closure_slot + 1;
    bool has_calls = false;
    for(SQInteger ip = 0; ip < proto->_ninstructions; ++ip)
        has_calls = has_calls || proto->_instructions[ip].op == _OP_CALL || proto->_instructions[ip].op == _OP_TAILCALL;
    SQInteger closure_parameter;
    SQInteger leaf_scratch_slots = SQJitX64Calls::LeafScratchSlots(proto, entry_stack, analysis,
        0, proto->_ninstructions - 1, closure_parameter);
    // Keep accumulators in XMM across call-free loops even when the body
    // exceeds the leaf inliner budget. Recursive entries require canonical
    // stack slots and helper-heavy math pays a spill cost on every call.
    const bool scalar_leaf = native->_scalarized && !recursive &&
        proto->_stacksize <= SQJitLeafPlan::MAX_SLOTS && proto->_ninstructions <= SQJitLeafPlan::MAX_INSTRUCTIONS;
    buf.cache_floats = (leaf_scratch_slots > 0 || scalar_leaf || (!recursive && !has_calls)) && !uses_write_log;
    SQJitVirtualArrayPlan virtual_arrays;
    virtual_arrays.Build(proto, analysis, 0, proto->_ninstructions - 1);
    ComparisonTemps temps(proto, analysis, 0, 0, proto->_ninstructions - 1, closure_parameter, !native->_scalarized);
    const bool branches = temps.HasBranches();
    const bool needs_journal = uses_write_log || branches;
    SQInteger last_reserved_slot = has_calls ? closure_slot + 3 + leaf_scratch_slots : needs_journal ? write_log_slot : closure_slot;
    const SQInteger virtual_base = last_reserved_slot + 1;
    last_reserved_slot += virtual_arrays.slots;
    const SQInteger numeric_scratch = last_reserved_slot + 1;
    last_reserved_slot += 2;
    SQJitMemberPlan member_plan;
    member_plan.Build(proto, entry_stack, analysis, 0, proto->_ninstructions - 1);
    const SQInteger member_base = last_reserved_slot + 1;
    last_reserved_slot += member_plan.Words();
    static_assert(alignof(SQJitWriteLog) <= sizeof(SQInteger), "native frame alignment");
    const SQInteger temp_type_slot = branches ? ++last_reserved_slot : -1;
    if(needs_journal) last_reserved_slot += (sizeof(SQJitWriteLog) + sizeof(SQInteger) - 1) / sizeof(SQInteger);
    const NativeJournalFrame journal = {uses_write_log, write_log_slot, last_reserved_slot, temp_type_slot};
    SQInteger frame_size = (last_reserved_slot + 1) * (SQInteger)sizeof(SQInteger);
    frame_size = ((frame_size + 15) & ~(SQInteger)15) + 8;

    if(!sqjit_native_emit_push_rbp(&buf) ||
        !sqjit_native_emit_push_abi_preserved_arg_regs(&buf) ||
        !sqjit_native_emit_push_r12(&buf) ||
        !sqjit_native_emit_push_r13(&buf) ||
        !sqjit_native_emit_push_rbx(&buf) ||
        !sqjit_native_emit_push_r14(&buf) ||
        !sqjit_native_emit_push_r15(&buf) ||
        !sqjit_native_emit_mov_rbp_rsp(&buf) ||
        !sqjit_native_emit_alloc_frame(&buf, frame_size) ||
        !sqjit_native_emit_mov_r12_rsi(&buf) ||
        !sqjit_native_emit_mov_r13_rdi(&buf) ||
        !sqjit_native_emit_mov_rax_arg3(&buf) ||
        !sqjit_native_emit_mov_local_mem_rax(&buf, closure_slot)) {
        return false;
    }
    // Lowered object plans have private register numbers. Only original
    // bytecode may publish its scratch slots into the interpreter frame.
    bool guarded_float_method = false;
    if(!native->_scalarized && !emit_float_method(buf, proto, entry_stack, dependencies,
        closure_slot, numeric_scratch, guarded_float_method)) return false;
    for(SQInteger n = 0; n < proto->_nparameters; n++) {
        slots[n].kind = SQ_JIT_SLOT_STACK_OBJECT;
        slots[n].stack_object_reg = n;
    }

    auto emit_guard_fail_jump = [&]() -> bool {
        SQInteger patch_offset = 0;
        return sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_NE, &patch_offset) &&
            sqjit_native_record_reloc(guard_fail_relocs, &nguard_fail_relocs,
                MAX_FUNC_STACKSIZE + 512, patch_offset, -1);
    };

    std::vector<SQInteger> shadow_misses;
    if(!emit_shadow_write_guards(proto, analysis, 0, proto->_ninstructions - 1,
        proto->_nparameters, buf, shadow_misses)) return false;

    if(!journal.Open(buf, sqjit_context(proto->_sharedstate))) return false;


    auto load_literal_slot = [&](SQInteger dst, SQInteger literal_index, bool materialize_int) -> bool {
        if(dst < 0 || dst >= MAX_FUNC_STACKSIZE ||
            literal_index < 0 || literal_index >= proto->_nliterals) {
            return false;
        }
        if(sq_type(proto->_literals[literal_index]) == OT_INTEGER) {
            SQInteger value = _integer(proto->_literals[literal_index]);
            if(materialize_int && !sqjit_native_emit_mov_mem_integer(&buf, dst, value)) {
                return false;
            }
            slots[dst].kind = SQ_JIT_SLOT_INT;
            slots[dst].stack_object_reg = -1;
            slots[dst].literal_object_index = -1;
            slots[dst].int_materialized = materialize_int;
            slots[dst].float_materialized = false;
            slots[dst].known_const = true;
            slots[dst].const_value = value;
        }
        else if(sq_type(proto->_literals[literal_index]) == OT_FLOAT) {
            SQFloat value = _float(proto->_literals[literal_index]);
            if(!sqjit_native_emit_mov_local_float_const(&buf, dst, value)) {
                return false;
            }
            slots[dst].kind = SQ_JIT_SLOT_FLOAT;
            slots[dst].stack_object_reg = -1;
            slots[dst].literal_object_index = -1;
            slots[dst].int_materialized = false;
            slots[dst].float_materialized = true;
            slots[dst].known_const = true;
            slots[dst].float_const_value = value;
        }
        else {
            slots[dst].kind = SQ_JIT_SLOT_LITERAL_OBJECT;
            slots[dst].stack_object_reg = -1;
            slots[dst].literal_object_index = literal_index;
            slots[dst].int_materialized = false;
            slots[dst].float_materialized = false;
            slots[dst].known_const = false;
        }
        return true;
    };

    auto ensure_int_slot = [&](SQInteger slot) -> bool {
        if(slot < 0 || slot >= MAX_FUNC_STACKSIZE) {
            return false;
        }
        if(slots[slot].kind == SQ_JIT_SLOT_INT) {
            if(!slots[slot].int_materialized) {
                if(!slots[slot].known_const || !sqjit_native_emit_mov_mem_integer(&buf, slot, slots[slot].const_value)) {
                    return false;
                }
                slots[slot].int_materialized = true;
            }
            return true;
        }
        if(slots[slot].kind != SQ_JIT_SLOT_STACK_OBJECT || slots[slot].stack_object_reg < 0) {
            return false;
        }
        if(!sqjit_native_emit_cmp_stack_type_i32(&buf, slots[slot].stack_object_reg, OT_INTEGER) ||
            !emit_guard_fail_jump() ||
            !sqjit_native_emit_mov_rax_stack_value(&buf, slots[slot].stack_object_reg) ||
            !sqjit_native_emit_mov_mem_rax(&buf, slot)) {
            return false;
        }
        slots[slot].kind = SQ_JIT_SLOT_INT;
        slots[slot].stack_object_reg = -1;
        slots[slot].literal_object_index = -1;
        slots[slot].int_materialized = true;
        slots[slot].float_materialized = false;
        slots[slot].known_const = false;
        return true;
    };

    auto ensure_float_slot = [&](SQInteger slot) -> bool {
        if(slot < 0 || slot >= MAX_FUNC_STACKSIZE) {
            return false;
        }
        if(slots[slot].kind == SQ_JIT_SLOT_FLOAT) {
            if(!slots[slot].float_materialized) {
                if(!slots[slot].known_const ||
                    !sqjit_native_emit_mov_local_float_const(&buf, slot, slots[slot].float_const_value)) {
                    return false;
                }
                slots[slot].float_materialized = true;
            }
            return true;
        }
        if(slots[slot].kind != SQ_JIT_SLOT_STACK_OBJECT || slots[slot].stack_object_reg < 0) {
            return false;
        }
        if(!sqjit_native_emit_cmp_stack_type_i32(&buf, slots[slot].stack_object_reg, OT_FLOAT) ||
            !emit_guard_fail_jump() ||
            !sqjit_native_emit_mov_xmm0_stack_float_value(&buf, slots[slot].stack_object_reg) ||
            !sqjit_native_emit_mov_local_float_xmm0(&buf, slot)) {
            return false;
        }
        slots[slot].kind = SQ_JIT_SLOT_FLOAT;
        slots[slot].stack_object_reg = -1;
        slots[slot].literal_object_index = -1;
        slots[slot].int_materialized = false;
        slots[slot].float_materialized = true;
        slots[slot].known_const = false;
        return true;
    };

    auto emit_outer_get_integer = [&](SQInteger dst, SQInteger outer_index) -> bool {
        if(dst < 0 || dst >= MAX_FUNC_STACKSIZE || outer_index < 0 ||
            outer_index >= proto->_noutervalues) {
            return false;
        }
        SQInteger patch_offset = 0;
        if(!sqjit_native_emit_mov_rdi_mem(&buf, closure_slot) ||
            !sqjit_native_emit_mov_rsi_i64(&buf, outer_index) ||
            !sqjit_native_emit_lea_rdx_mem(&buf, dst) ||
            !sqjit_native_emit_mov_rax_ptr(&buf, (const void *)sqjit_helper_outer_get_integer) ||
            !sqjit_native_emit_call_rax(&buf) ||
            !sqjit_native_emit_test_rax_rax(&buf) ||
            !sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_E, &patch_offset) ||
            !sqjit_native_record_reloc(guard_fail_relocs, &nguard_fail_relocs,
                MAX_FUNC_STACKSIZE + 512, patch_offset, -1) ||
            !sqjit_native_sync_pinned_slot_from_local(&buf, dst)) {
            return false;
        }
        slots[dst].kind = SQ_JIT_SLOT_INT;
        slots[dst].stack_object_reg = -1;
        slots[dst].literal_object_index = -1;
        slots[dst].int_materialized = true;
        slots[dst].float_materialized = false;
        slots[dst].known_const = false;
        return true;
    };

    auto emit_outer_get_float = [&](SQInteger dst, SQInteger outer_index) -> bool {
        if(dst < 0 || dst >= MAX_FUNC_STACKSIZE || outer_index < 0 ||
            outer_index >= proto->_noutervalues) {
            return false;
        }
        SQInteger patch_offset = 0;
        if(!sqjit_native_emit_mov_rdi_mem(&buf, closure_slot) ||
            !sqjit_native_emit_mov_rsi_i64(&buf, outer_index) ||
            !sqjit_native_emit_lea_rdx_mem(&buf, dst) ||
            !sqjit_native_emit_mov_rax_ptr(&buf, (const void *)sqjit_helper_outer_get_float) ||
            !sqjit_native_emit_call_rax(&buf) ||
            !sqjit_native_emit_test_rax_rax(&buf) ||
            !sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_E, &patch_offset) ||
            !sqjit_native_record_reloc(guard_fail_relocs, &nguard_fail_relocs,
                MAX_FUNC_STACKSIZE + 512, patch_offset, -1)) {
            return false;
        }
        slots[dst].kind = SQ_JIT_SLOT_FLOAT;
        slots[dst].stack_object_reg = -1;
        slots[dst].literal_object_index = -1;
        slots[dst].int_materialized = false;
        slots[dst].float_materialized = true;
        slots[dst].known_const = false;
        return true;
    };

    auto emit_new_array = [&](SQInteger dst, SQInteger reserve) -> bool {
        if(dst < proto->_nparameters || dst >= MAX_FUNC_STACKSIZE || reserve < 0) {
            return false;
        }
        SQInteger patch_offset = 0;
        if(!sqjit_native_emit_mov_rdi_r13(&buf) ||
            !sqjit_native_emit_mov_rsi_local_mem(&buf, closure_slot) ||
            !sqjit_native_emit_mov_rdx_i64(&buf, dst) ||
            !sqjit_native_emit_mov_rcx_imm64(&buf, reserve) ||
            !sqjit_native_emit_mov_rax_ptr(&buf, (const void *)sqjit_helper_new_array) ||
            !sqjit_native_emit_call_rax(&buf) ||
            !sqjit_native_emit_test_rax_rax(&buf) ||
            !sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_E, &patch_offset) ||
            !sqjit_native_record_reloc(guard_fail_relocs, &nguard_fail_relocs,
                MAX_FUNC_STACKSIZE + 512, patch_offset, -1)) {
            return false;
        }
        slots[dst].kind = SQ_JIT_SLOT_STACK_OBJECT;
        slots[dst].stack_object_reg = dst;
        if(stack_live_slots <= dst) stack_live_slots = dst + 1;
        slots[dst].literal_object_index = -1;
        slots[dst].int_materialized = false;
        slots[dst].float_materialized = false;
        slots[dst].known_const = false;
        return true;
    };

    auto emit_append_array_stack = [&](SQInteger array_reg, SQInteger value_reg) -> bool {
        if(array_reg < 0 || array_reg >= MAX_FUNC_STACKSIZE ||
            value_reg < 0 || value_reg >= MAX_FUNC_STACKSIZE) {
            return false;
        }
        SQInteger patch_offset = 0;
        if(slots[value_reg].kind == SQ_JIT_SLOT_FLOAT) {
            if(!ensure_float_slot(value_reg) ||
                !sqjit_native_emit_mov_rdi_r13(&buf) ||
                !sqjit_native_emit_mov_rsi_i64(&buf, array_reg) ||
                !sqjit_native_emit_lea_rdx_mem(&buf, value_reg) ||
                !sqjit_native_emit_mov_rax_ptr(&buf, (const void *)sqjit_helper_array_append_float_local)) {
                return false;
            }
        }
        else {
            if(!ensure_int_slot(value_reg) ||
                !sqjit_native_emit_mov_rdi_r13(&buf) ||
                !sqjit_native_emit_mov_rsi_i64(&buf, array_reg) ||
                !sqjit_native_emit_mov_rdx_mem(&buf, value_reg) ||
                !sqjit_native_emit_mov_rax_ptr(&buf, (const void *)sqjit_helper_array_append_integer_local)) {
                return false;
            }
        }
        return sqjit_native_emit_call_rax(&buf) &&
            sqjit_native_emit_test_rax_rax(&buf) &&
            sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_E, &patch_offset) &&
            sqjit_native_record_reloc(guard_fail_relocs, &nguard_fail_relocs,
                MAX_FUNC_STACKSIZE + 512, patch_offset, -1);
    };

    auto emit_append_array_integer = [&](SQInteger array_reg, SQInteger value) -> bool {
        if(array_reg < 0 || array_reg >= MAX_FUNC_STACKSIZE) {
            return false;
        }
        SQInteger patch_offset = 0;
        return sqjit_native_emit_mov_rdi_r13(&buf) &&
            sqjit_native_emit_mov_rsi_i64(&buf, array_reg) &&
            sqjit_native_emit_mov_rdx_i64(&buf, value) &&
            sqjit_native_emit_mov_rax_ptr(&buf, (const void *)sqjit_helper_array_append_integer_local) &&
            sqjit_native_emit_call_rax(&buf) &&
            sqjit_native_emit_test_rax_rax(&buf) &&
            sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_E, &patch_offset) &&
            sqjit_native_record_reloc(guard_fail_relocs, &nguard_fail_relocs,
                MAX_FUNC_STACKSIZE + 512, patch_offset, -1);
    };

    auto emit_return_stack_object = [&](SQInteger reg) -> bool {
        if(reg < 0 || reg >= MAX_FUNC_STACKSIZE) {
            return false;
        }
        SQInteger patch_offset = 0;
        return sqjit_native_emit_mov_rdi_r13(&buf) &&
            sqjit_native_emit_mov_rsi_i64(&buf, reg) &&
            sqjit_native_emit_mov_rdx_r12(&buf) &&
            sqjit_native_emit_mov_rax_ptr(&buf, (const void *)sqjit_helper_return_stack_object) &&
            sqjit_native_emit_call_rax(&buf) &&
            sqjit_native_emit_test_rax_rax(&buf) &&
            sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_E, &patch_offset) &&
            sqjit_native_record_reloc(guard_fail_relocs, &nguard_fail_relocs,
                MAX_FUNC_STACKSIZE + 512, patch_offset, -1);
    };

    auto mark_int_slot = [&](SQInteger slot) -> bool {
        if(slot == 0xFF) return true;
        if(slot < 0 || slot >= proto->_stacksize) return false;
        slots[slot].MarkScalar(SQ_JIT_SLOT_INT, false);
        return true;
    };

    auto mark_float_slot = [&](SQInteger slot) -> bool {
        if(slot == 0xFF) return true;
        if(slot < 0 || slot >= proto->_stacksize) return false;
        slots[slot].MarkScalar(SQ_JIT_SLOT_FLOAT, false);
        return true;
    };

    auto mark_bool_slot = [&](SQInteger slot) -> bool {
        if(!mark_int_slot(slot)) return false;
        if(slot != 0xFF) slots[slot].kind = SQ_JIT_SLOT_BOOL;
        return true;
    };

    auto copy_bool_slot = [&](SQInteger dst, SQInteger src) -> bool {
        return dst == 0xFF ||
            (src >= 0 && src < proto->_stacksize && slots[src].kind == SQ_JIT_SLOT_BOOL &&
             sqjit_native_emit_mov_rax_mem(&buf, src) &&
             sqjit_native_emit_mov_mem_rax(&buf, dst) && mark_bool_slot(dst));
    };

    auto copy_int_slot = [&](SQInteger dst, SQInteger src) -> bool {
        if(dst == 0xFF) {
            return true;
        }
        if(dst < 0 || dst >= MAX_FUNC_STACKSIZE || !ensure_int_slot(src) ||
            !sqjit_native_emit_mov_rax_mem(&buf, src) ||
            !sqjit_native_emit_mov_mem_rax(&buf, dst) ||
            !mark_int_slot(dst)) {
            return false;
        }
        slots[dst].known_const = slots[src].known_const;
        slots[dst].const_value = slots[src].const_value;
        return true;
    };

    auto copy_float_slot = [&](SQInteger dst, SQInteger src) -> bool {
        if(dst == 0xFF) {
            return true;
        }
        if(dst < 0 || dst >= MAX_FUNC_STACKSIZE || !ensure_float_slot(src) ||
            !sqjit_native_emit_copy_float(&buf, dst, src) ||
            !mark_float_slot(dst)) {
            return false;
        }
        slots[dst].known_const = slots[src].known_const;
        slots[dst].float_const_value = slots[src].float_const_value;
        return true;
    };

    auto emit_table_set_integer_literal = [&](SQInteger target, SQInteger base, SQInteger literal_index, SQInteger value) -> bool {
        if(!uses_write_log || base < 0 || base >= MAX_FUNC_STACKSIZE ||
            literal_index < 0 || literal_index >= proto->_nliterals ||
            value < 0 || value >= MAX_FUNC_STACKSIZE ||
            slots[base].kind != SQ_JIT_SLOT_STACK_OBJECT || slots[base].stack_object_reg < 0 ||
            !ensure_int_slot(value)) {
            return false;
        }
        SQInteger patch_offset = 0;
        if(!sqjit_native_emit_lea_rdi_mem(&buf, write_log_slot) ||
            !sqjit_native_emit_mov_rsi_r13(&buf) ||
            !sqjit_native_emit_mov_rdx_i64(&buf, slots[base].stack_object_reg) ||
            !sqjit_native_emit_mov_rcx_imm64(&buf, (SQInteger)(intptr_t)&proto->_literals[literal_index]) ||
            !sqjit_native_emit_mov_r8_mem(&buf, value) ||
            !sqjit_native_emit_mov_rax_ptr(&buf, (const void *)sqjit_helper_table_set_integer_logged) ||
            !sqjit_native_emit_call_rax(&buf) ||
            !sqjit_native_emit_test_rax_rax(&buf) ||
            !sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_E, &patch_offset) ||
            !sqjit_native_record_reloc(guard_fail_relocs, &nguard_fail_relocs,
                MAX_FUNC_STACKSIZE + 512, patch_offset, -1) ||
            !copy_int_slot(target, value)) {
            return false;
        }
        return true;
    };

    auto emit_table_set_float_literal = [&](SQInteger target, SQInteger base, SQInteger literal_index, SQInteger value) -> bool {
        if(!uses_write_log || base < 0 || base >= MAX_FUNC_STACKSIZE ||
            literal_index < 0 || literal_index >= proto->_nliterals ||
            value < 0 || value >= MAX_FUNC_STACKSIZE ||
            slots[base].kind != SQ_JIT_SLOT_STACK_OBJECT || slots[base].stack_object_reg < 0 ||
            !ensure_float_slot(value)) {
            return false;
        }
        SQInteger patch_offset = 0;
        if(!sqjit_native_emit_lea_rdi_mem(&buf, write_log_slot) ||
            !sqjit_native_emit_mov_rsi_r13(&buf) ||
            !sqjit_native_emit_mov_rdx_i64(&buf, slots[base].stack_object_reg) ||
            !sqjit_native_emit_mov_rcx_imm64(&buf, (SQInteger)(intptr_t)&proto->_literals[literal_index]) ||
            !sqjit_native_emit_lea_r8_mem(&buf, value) ||
            !sqjit_native_emit_mov_rax_ptr(&buf, (const void *)sqjit_helper_table_set_float_logged) ||
            !sqjit_native_emit_call_rax(&buf) ||
            !sqjit_native_emit_test_rax_rax(&buf) ||
            !sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_E, &patch_offset) ||
            !sqjit_native_record_reloc(guard_fail_relocs, &nguard_fail_relocs,
                MAX_FUNC_STACKSIZE + 512, patch_offset, -1) ||
            !copy_float_slot(target, value)) {
            return false;
        }
        return true;
    };

    auto slot_is_observed_float = [&](SQInteger slot) -> bool {
        return slot >= 0 && slot < MAX_FUNC_STACKSIZE &&
            ((slots[slot].kind == SQ_JIT_SLOT_FLOAT) ||
            (slots[slot].kind == SQ_JIT_SLOT_STACK_OBJECT && slots[slot].stack_object_reg >= 0 &&
                sq_type(entry_stack[slots[slot].stack_object_reg]) == OT_FLOAT));
    };

    auto emit_integer_equality = [&](SQInteger target, SQInteger left, SQInteger right, bool negated, bool right_is_literal) -> bool {
        if(target < 0 || target >= MAX_FUNC_STACKSIZE || !ensure_int_slot(left) ||
            (!right_is_literal && !ensure_int_slot(right)) ||
            !sqjit_native_emit_mov_rax_mem(&buf, left)) {
            return false;
        }
        if(right_is_literal) {
            if(right < 0 || right >= proto->_nliterals ||
                sq_type(proto->_literals[right]) != OT_INTEGER ||
                !sqjit_native_is_int32(_integer(proto->_literals[right])) ||
                !sqjit_native_emit_cmp_rax_i32(&buf, _integer(proto->_literals[right]))) {
                return false;
            }
        }
        else {
            if(!sqjit_native_emit_cmp_rax_mem(&buf, right)) {
                return false;
            }
        }
        if(!sqjit_native_emit_setcc_rax(&buf, negated ? 0x95 : 0x94) ||
            !sqjit_native_emit_mov_mem_rax(&buf, target) ||
            !mark_bool_slot(target)) {
            return false;
        }
        return true;
    };

    auto slot_is_float = [&](SQInteger slot) -> bool {
        return slot >= 0 && slot < MAX_FUNC_STACKSIZE && slots[slot].kind == SQ_JIT_SLOT_FLOAT;
    };

    auto float_operand = [&](SQInteger slot, SQInteger scratch) -> SQInteger {
        if(slot_is_observed_float(slot)) return ensure_float_slot(slot) ? slot : -1;
        if(!ensure_int_slot(slot) || !sqjit_native_emit_mov_rax_mem(&buf,slot) ||
            !sqjit_native_emit_convert_rax_float(&buf) ||
            !sqjit_native_emit_mov_local_float_xmm0(&buf,scratch)) return -1;
        return scratch; // Preserve the original integer slot and its tag.
    };
    auto emit_float_binary = [&](SQInteger ip, SQOpcode op, SQInteger dst, SQInteger left, SQInteger right) -> bool {
        // Integer/integer division retains truncating interpreter semantics.
        if(!slot_is_observed_float(left) && !slot_is_observed_float(right)) return false;
        SQInteger lhs = float_operand(left,numeric_scratch);
        SQInteger rhs = float_operand(right,numeric_scratch+1);
        if(dst < 0 || dst >= MAX_FUNC_STACKSIZE || lhs < 0 || rhs < 0 ||
            !sqjit_native_emit_float_binary(&buf, op, dst, lhs, rhs,
                lhs == numeric_scratch || !analysis.live_in[ip+1].test(lhs)) ||
            !mark_float_slot(dst)) {
            return false;
        }
        return true;
    };

    SQJitX64Memory memory(proto, entry_stack, buf, dependencies, slots, analysis, proto->_ninstructions - 1, false,
        ensure_int_slot, [&](SQJitNativeJcc condition) {
            SQInteger patch = 0;
            return sqjit_native_emit_jcc_placeholder(&buf, condition, &patch) &&
                sqjit_native_record_reloc(guard_fail_relocs, &nguard_fail_relocs,
                    MAX_FUNC_STACKSIZE + 512, patch, -1);
        }, &virtual_arrays, virtual_base, ensure_float_slot, &member_plan, member_base);

    SQJitX64Calls calls(proto, entry_stack, buf, dependencies, slots, closure_slot, false,
        ensure_int_slot, ensure_float_slot, emit_guard_fail_jump, leaf_scratch_slots, closure_parameter);
    if(!member_plan.fields.empty()) calls.RequireStableHeap();
    if(!calls.HoistGuards(analysis, 0, proto->_ninstructions - 1) ||
        !memory.HoistArrayGuards(0) || !memory.HoistMembers()) return false;

    if(!recursive && !uses_write_log && calls.HasMath()) buf.cache_floats = true;

    // Parameter loads must dominate every native use. Loading on the first
    // lowered branch leaves later arms uninitialized if that arm is skipped.
    // Loading inside a loop also reinitializes parameters changed by a backedge.
    SQSlotSet entry_parameters;
    bool has_branches = false;
    for(SQInteger ip=0; ip<proto->_ninstructions; ++ip) {
        entry_parameters |= analysis.loop_written[ip];
        has_branches = has_branches || analysis.facts[ip].target >= 0;
    }
    if(has_branches) entry_parameters |= analysis.live_in[0];
    if(!buf.integer_registers.empty())
        for(SQInteger n=1; n<proto->_nparameters; ++n) entry_parameters.set(n);
    if(recursive) {
        if(needs_journal || has_calls || !shadow_misses.empty() || buf.cache_floats) return false;
        for(SQInteger n=1;n<proto->_nparameters;++n) {
            if(sq_type(entry_stack[n])!=OT_INTEGER) return false;
            entry_parameters.set(n);
        }
    }
    for(SQInteger n=0; n<proto->_nparameters; ++n) if(entry_parameters.test(n)) {
        if(sq_type(entry_stack[n]) == OT_INTEGER) { if(!ensure_int_slot(n)) return false; }
        else if(sq_type(entry_stack[n]) == OT_FLOAT) { if(!ensure_float_slot(n)) return false; }
        else if(sq_type(entry_stack[n]) == OT_BOOL) {
            // A loop-carried Boolean must be loaded before the backedge just
            // like integers/floats. Loading it inside an inlined leaf call
            // resets it to the original VM argument on every iteration.
            if(!sqjit_native_emit_cmp_stack_type_i32(&buf, n, OT_BOOL) ||
                !emit_guard_fail_jump() || !sqjit_native_emit_mov_rax_stack_value(&buf, n) ||
                !sqjit_native_emit_mov_mem_rax(&buf, n) || !mark_bool_slot(n)) return false;
        }
    }

    if(recursive && !self.begin(frame_size,guard_fail_relocs,nguard_fail_relocs)) return false;
    SQJitX64FloatLoops float_loops(proto, analysis, 0, proto->_ninstructions - 1, buf.cache_floats);

    // At a label with no fallthrough, the preceding arm may have reused
    // live slots for unrelated temporaries before returning. Recover scalar
    // tags from a real predecessor. TypeFlow still checks every incoming
    // edge for incompatible representations before installing the code.
    std::vector<std::vector<std::pair<SQInteger, SQJitSlotKind>>> branch_types(proto->_ninstructions);
    for(SQInteger ip = 0; ip < proto->_ninstructions; ip++) {
        for(const auto &value : branch_types[ip]) slots[value.first].MarkScalar(value.second, false);
        // A deferred immediate can die at its only use. Materializing it at
        // a later label could overwrite the next occupant of its register.
        if(!buf.integer_registers.empty()) for(SQInteger n=1; n<proto->_stacksize; ++n)
            if(!analysis.live_in[ip].test(n)) slots[n].known_const = false;
        // A value initialized before a loop is not constant in its body when
        // the backedge can change it (notably an array index incremented at
        // the end). Materialize the initial value before the jump target.
        for(SQInteger slot = 0; slot < proto->_stacksize; ++slot) {
            if(!slots[slot].known_const || !analysis.loop_written[ip].test(slot)) continue;
            if(slots[slot].kind == SQ_JIT_SLOT_INT && !ensure_int_slot(slot)) return false;
            if(slots[slot].kind == SQ_JIT_SLOT_FLOAT && !ensure_float_slot(slot)) return false;
            slots[slot].known_const = false;
        }
        // Constants from only one predecessor cannot describe a join. Any
        // delayed load is emitted on its own predecessor before the label.
        if(analysis.leaders[ip]) for(SQInteger n = 0; n < proto->_stacksize; ++n) {
            if(!slots[n].known_const) continue;
            if(slots[n].kind == SQ_JIT_SLOT_INT && !ensure_int_slot(n)) return false;
            if(slots[n].kind == SQ_JIT_SLOT_FLOAT && !ensure_float_slot(n)) return false;
            slots[n].known_const = false; slots[n].const_value = 0;
        }
        // Native scalar temporaries are private; guards replay from the VM
        // stack. Whole functions only need live values, while loop regions
        // conservatively retain VM locals for their existing exit writeback.
        for(SQInteger n=0; n<proto->_stacksize; ++n)
            if(!analysis.live_in[ip].test(n)) sqjit_native_discard_float_slot(&buf, n);
        sqjit_native_discard_float_slot(&buf, numeric_scratch);
        sqjit_native_discard_float_slot(&buf, numeric_scratch + 1);
        if(analysis.leaders[ip] && !float_loops.Enter(ip, buf, slots)) return false;
        ip_to_offset[ip] = buf.size;
        attempt.SetIP(ip);
        const SQInstruction &inst = proto->_instructions[ip];
        calls.Begin(inst);

        switch(inst.op) {
            case _OP_DMOVE:
                if((!unused_callback_receiver(proto, analysis, ip, proto->_ninstructions - 1, closure_parameter) &&
                    !calls.CopyScalar(inst._arg0, inst._arg1)) || !calls.CopyScalar(inst._arg2, inst._arg3))
                    return attempt.Reject(ip, SQ_JIT_REJECT_OTHER, "unsupported paired scalar move");
                break;
            case _OP_PREPCALL: case _OP_PREPCALLK:
                if(!calls.Prepare(inst, 0, proto->_ninstructions - 1)) return attempt.Reject(ip, SQ_JIT_REJECT_CALL, "unsupported callee or receiver");
                break;
            case _OP_CALL:
            case _OP_TAILCALL:
                if(!calls.Call(inst, temps.Scalar(ip), temp_type_slot)) return attempt.Reject(ip, SQ_JIT_REJECT_CALL, "unsupported call arguments");
                break;
            case _OP_LINE:
                break;
            case _OP_LOADINT: {
                SQInteger value = sqjit_loadint_value(inst);
                bool materialize_int = !sqjit_next_consumes_load_as_immediate(proto, analysis, ip, inst._arg0, proto->_ninstructions - 1);
                if(materialize_int && !sqjit_native_emit_mov_mem_imm32(&buf, inst._arg0, value)) {
                    return false;
                }
                slots[inst._arg0].kind = SQ_JIT_SLOT_INT;
                slots[inst._arg0].stack_object_reg = -1;
                slots[inst._arg0].literal_object_index = -1;
                slots[inst._arg0].int_materialized = materialize_int;
                slots[inst._arg0].known_const = true;
                slots[inst._arg0].const_value = value;
                break;
            }
            case _OP_LOADFLOAT: {
                SQFloat value;
                if(!sqjit_loadfloat_value(inst, &value) ||
                    !sqjit_native_emit_mov_local_float_const(&buf, inst._arg0, value)) {
                    return false;
                }
                slots[inst._arg0].kind = SQ_JIT_SLOT_FLOAT;
                slots[inst._arg0].stack_object_reg = -1;
                slots[inst._arg0].literal_object_index = -1;
                slots[inst._arg0].int_materialized = false;
                slots[inst._arg0].float_materialized = true;
                slots[inst._arg0].known_const = true;
                slots[inst._arg0].float_const_value = value;
                break;
            }
            case _OP_LOAD: {
                if(!load_literal_slot(inst._arg0, inst._arg1,
                    !sqjit_next_consumes_load_as_immediate(proto, analysis, ip, inst._arg0, proto->_ninstructions - 1))) {
                    return false;
                }
                break;
            }
            case _OP_DLOAD: {
                if(!load_literal_slot(inst._arg0, inst._arg1,
                    !sqjit_next_consumes_load_as_immediate(proto, analysis, ip, inst._arg0, proto->_ninstructions - 1)) ||
                    !load_literal_slot(inst._arg2, inst._arg3,
                    !sqjit_next_consumes_load_as_immediate(proto, analysis, ip, inst._arg2, proto->_ninstructions - 1))) {
                    return false;
                }
                break;
            }
            case _OP_LOADBOOL:
                if(!sqjit_native_emit_mov_mem_imm32(&buf, inst._arg0, inst._arg1 != 0) ||
                    !mark_bool_slot(inst._arg0)) return false;
                break;
            case _OP_MOVE:
                if((slots[inst._arg1].kind == SQ_JIT_SLOT_ARRAY_PTR || slots[inst._arg1].kind == SQ_JIT_SLOT_STRING_PTR) &&
                    memory.CopyObject(inst._arg0, inst._arg1)) break;
                if(slots[inst._arg1].kind == SQ_JIT_SLOT_BOOL) {
                    if(!copy_bool_slot(inst._arg0, inst._arg1)) return false;
                }
                else if(slots[inst._arg1].kind == SQ_JIT_SLOT_FLOAT) {
                    if(!copy_float_slot(inst._arg0, inst._arg1)) {
                        return false;
                    }
                }
                else if(slots[inst._arg1].kind == SQ_JIT_SLOT_INT) {
                    if(!ensure_int_slot(inst._arg1) ||
                        !sqjit_native_emit_mov_rax_mem(&buf, inst._arg1) ||
                        !sqjit_native_emit_mov_mem_rax(&buf, inst._arg0)) {
                        return false;
                    }
                    slots[inst._arg0].kind = SQ_JIT_SLOT_INT;
                    slots[inst._arg0].stack_object_reg = -1;
                    slots[inst._arg0].literal_object_index = -1;
                    slots[inst._arg0].int_materialized = true;
                    slots[inst._arg0].float_materialized = false;
                }
                else if(slots[inst._arg1].kind == SQ_JIT_SLOT_STACK_OBJECT) {
                    slots[inst._arg0].kind = SQ_JIT_SLOT_STACK_OBJECT;
                    slots[inst._arg0].stack_object_reg = slots[inst._arg1].stack_object_reg;
                    slots[inst._arg0].literal_object_index = -1;
                    slots[inst._arg0].int_materialized = false;
                    slots[inst._arg0].float_materialized = false;
                }
                else if(slots[inst._arg1].kind == SQ_JIT_SLOT_LITERAL_OBJECT) {
                    slots[inst._arg0].kind = SQ_JIT_SLOT_LITERAL_OBJECT;
                    slots[inst._arg0].stack_object_reg = -1;
                    slots[inst._arg0].literal_object_index = slots[inst._arg1].literal_object_index;
                    slots[inst._arg0].int_materialized = false;
                    slots[inst._arg0].float_materialized = false;
                }
                else {
                    return false;
                }
                slots[inst._arg0].known_const = slots[inst._arg1].kind != SQ_JIT_SLOT_BOOL && slots[inst._arg1].known_const;
                slots[inst._arg0].const_value = slots[inst._arg1].const_value;
                break;
            case _OP_GETOUTER:
                if(sqjit_observed_outer_value_type(closure, inst._arg1) == OT_FLOAT) {
                    if(!emit_outer_get_float(inst._arg0, inst._arg1)) {
                        return false;
                    }
                }
                else if(!emit_outer_get_integer(inst._arg0, inst._arg1)) {
                    return false;
                }
                break;
            case _OP_GET:
            case _OP_GETK: {
                SQInteger base = inst.op == _OP_GETK ? inst._arg2 : inst._arg1;
                SQInteger key = inst._arg2;
                SQInteger cached_key = inst.op == _OP_GETK ? inst._arg1 : member_plan.Key(ip, key);
                if(memory.HasMember(base, cached_key)) {
                    if(!memory.MemberGet(inst._arg0, base, cached_key)) return false;
                    break;
                }
                SQInteger literal = inst.op == _OP_GETK ? inst._arg1 :
                    slots[key].kind == SQ_JIT_SLOT_LITERAL_OBJECT ? slots[key].literal_object_index : -1;
                if(literal >= 0) {
                    if(literal >= proto->_nliterals) return false;
                    if(sq_type(proto->_literals[literal]) == OT_INTEGER) {
                        if(!memory.ArrayGet(ip, inst._arg0, base, -1, true,
                            _integer(proto->_literals[literal]))) return false;
                    }
                    else if(!memory.MemberGet(inst._arg0, base, literal, true)) return false;
                }
                else if(inst.op == _OP_GETK || !memory.ArrayGet(ip, inst._arg0, base, key,
                    slots[key].kind == SQ_JIT_SLOT_INT && slots[key].known_const, slots[key].const_value)) return false;
                break;
            }
            case _OP_NEWOBJ:
                if(memory.VirtualNew(ip)) break;
                if(inst._arg3 != NOT_ARRAY || !emit_new_array(inst._arg0, inst._arg1)) {
                    return false;
                }
                break;
            case _OP_APPENDARRAY:
                if(slots[inst._arg0].kind == SQ_JIT_SLOT_VIRTUAL_ARRAY) {
                    if(!memory.VirtualAppend(ip)) return false;
                    break;
                }
                if(inst._arg2 == AAT_STACK) {
                    if(!emit_append_array_stack(inst._arg0, inst._arg1)) {
                        return false;
                    }
                }
                else if(inst._arg2 == AAT_INT) {
                    if(!emit_append_array_integer(inst._arg0, sqjit_loadint_value(inst))) {
                        return false;
                    }
                }
                else {
                    return false;
                }
                break;
            case _OP_COMPARITH:
                if(!memory.ArrayCompound(inst, write_log_slot))
                    return attempt.Reject(ip, SQ_JIT_REJECT_ARRAY, "unsupported compound array update");
                break;
            case _OP_SET:
                {
                    SQInteger literal = member_plan.Key(ip, inst._arg2);
                    if(memory.HasMember(inst._arg1, literal)) {
                        if(!uses_write_log || !memory.MemberSetLiteral(inst._arg0, inst._arg1,
                            literal, inst._arg3, write_log_slot)) return false;
                        break;
                    }
                }
                if(slots[inst._arg2].kind == SQ_JIT_SLOT_LITERAL_OBJECT) {
                    SQInteger literal_index = slots[inst._arg2].literal_object_index;
                    if(literal_index < 0 || literal_index >= proto->_nliterals) {
                        return false;
                    }
                    if(sq_type(proto->_literals[literal_index]) == OT_INTEGER) {
                        if(slot_is_observed_float(inst._arg3)) {
                            if(!memory.ArraySet(inst._arg0, inst._arg1, -1, inst._arg3, write_log_slot, true, true, _integer(proto->_literals[literal_index]))) {
                                return false;
                            }
                        }
                        else if(!memory.ArraySet(inst._arg0, inst._arg1, -1, inst._arg3, write_log_slot, false, true, _integer(proto->_literals[literal_index]))) {
                            return false;
                        }
                    }
                    else if(slot_is_observed_float(inst._arg3)) {
                        if(!emit_table_set_float_literal(inst._arg0, inst._arg1,
                            literal_index, inst._arg3)) {
                            return false;
                        }
                    }
                    else if(!emit_table_set_integer_literal(inst._arg0, inst._arg1,
                        literal_index, inst._arg3)) {
                        return false;
                    }
                }
                else if(slots[inst._arg2].known_const) {
                    if(slot_is_observed_float(inst._arg3)) {
                        if(!memory.ArraySet(inst._arg0, inst._arg1, -1, inst._arg3, write_log_slot, true, true, slots[inst._arg2].const_value)) {
                            return false;
                        }
                    }
                    else if(!memory.ArraySet(inst._arg0, inst._arg1, -1, inst._arg3, write_log_slot, false, true, slots[inst._arg2].const_value)) {
                        return false;
                    }
                }
                else if(slot_is_observed_float(inst._arg3)) {
                    if(!memory.ArraySet(inst._arg0, inst._arg1, inst._arg2, inst._arg3, write_log_slot, true)) {
                        return false;
                    }
                }
                else if(!memory.ArraySet(inst._arg0, inst._arg1, inst._arg2, inst._arg3, write_log_slot, false)) {
                    return false;
                }
                break;
            case _OP_EQ:
            case _OP_NE:
                if(!emit_integer_equality(inst._arg0, inst._arg2, inst._arg1,
                    inst.op == _OP_NE, inst._arg3 != 0)) {
                    return false;
                }
                break;
            case _OP_ADD:
                {
                if(slot_is_observed_float(inst._arg1) || slot_is_observed_float(inst._arg2)) {
                    if(!emit_float_binary(ip, (SQOpcode)inst.op, inst._arg0, inst._arg2, inst._arg1)) {
                        return false;
                    }
                    break;
                }
                SQInteger imm = 0;
                if(sqjit_previous_loads_int_const(proto, analysis, ip, inst._arg1, &imm) && sqjit_native_is_int32(imm)) {
                    if(!ensure_int_slot(inst._arg2) ||
                        !sqjit_native_emit_mov_rax_mem(&buf, inst._arg2) ||
                        !sqjit_native_emit_add_rax_i32(&buf, imm) ||
                        !sqjit_native_emit_mov_mem_rax(&buf, inst._arg0)) {
                        return false;
                    }
                }
                else if(sqjit_previous_loads_int_const(proto, analysis, ip, inst._arg2, &imm) && sqjit_native_is_int32(imm)) {
                    if(!ensure_int_slot(inst._arg1) ||
                        !sqjit_native_emit_mov_rax_mem(&buf, inst._arg1) ||
                        !sqjit_native_emit_add_rax_i32(&buf, imm) ||
                        !sqjit_native_emit_mov_mem_rax(&buf, inst._arg0)) {
                        return false;
                    }
                }
                else {
                    if(!ensure_int_slot(inst._arg1) || !ensure_int_slot(inst._arg2) ||
                        !sqjit_native_emit_mov_rax_mem(&buf, inst._arg2) ||
                        !sqjit_native_emit_add_rax_mem(&buf, inst._arg1) ||
                        !sqjit_native_emit_mov_mem_rax(&buf, inst._arg0)) {
                        return false;
                    }
                }
                slots[inst._arg0].kind = SQ_JIT_SLOT_INT;
                slots[inst._arg0].stack_object_reg = -1;
                slots[inst._arg0].literal_object_index = -1;
                slots[inst._arg0].int_materialized = true;
                slots[inst._arg0].float_materialized = false;
                slots[inst._arg0].known_const = false;
                break;
                }
            case _OP_SUB:
                {
                if(slot_is_observed_float(inst._arg1) || slot_is_observed_float(inst._arg2)) {
                    if(!emit_float_binary(ip, (SQOpcode)inst.op, inst._arg0, inst._arg2, inst._arg1)) {
                        return false;
                    }
                    break;
                }
                SQInteger imm = 0;
                if(sqjit_previous_loads_int_const(proto, analysis, ip, inst._arg1, &imm) && sqjit_native_is_int32(imm)) {
                    if(!ensure_int_slot(inst._arg2) ||
                        !sqjit_native_emit_mov_rax_mem(&buf, inst._arg2) ||
                        !sqjit_native_emit_sub_rax_i32(&buf, imm) ||
                        !sqjit_native_emit_mov_mem_rax(&buf, inst._arg0)) {
                        return false;
                    }
                }
                else {
                    if(!ensure_int_slot(inst._arg1) || !ensure_int_slot(inst._arg2) ||
                        !sqjit_native_emit_mov_rax_mem(&buf, inst._arg2) ||
                        !sqjit_native_emit_sub_rax_mem(&buf, inst._arg1) ||
                        !sqjit_native_emit_mov_mem_rax(&buf, inst._arg0)) {
                        return false;
                    }
                }
                slots[inst._arg0].kind = SQ_JIT_SLOT_INT;
                slots[inst._arg0].stack_object_reg = -1;
                slots[inst._arg0].literal_object_index = -1;
                slots[inst._arg0].int_materialized = true;
                slots[inst._arg0].float_materialized = false;
                slots[inst._arg0].known_const = false;
                break;
                }
            case _OP_MUL:
                {
                if(slot_is_observed_float(inst._arg1) || slot_is_observed_float(inst._arg2)) {
                    if(!emit_float_binary(ip, (SQOpcode)inst.op, inst._arg0, inst._arg2, inst._arg1)) {
                        return false;
                    }
                    break;
                }
                SQInteger imm = 0;
                if(sqjit_previous_loads_int_const(proto, analysis, ip, inst._arg1, &imm) && sqjit_native_is_int32(imm)) {
                    if(!ensure_int_slot(inst._arg2) ||
                        !sqjit_native_emit_mov_rax_mem(&buf, inst._arg2) ||
                        !sqjit_native_emit_imul_rax_i32(&buf, imm) ||
                        !sqjit_native_emit_mov_mem_rax(&buf, inst._arg0)) {
                        return false;
                    }
                }
                else if(sqjit_previous_loads_int_const(proto, analysis, ip, inst._arg2, &imm) && sqjit_native_is_int32(imm)) {
                    if(!ensure_int_slot(inst._arg1) ||
                        !sqjit_native_emit_mov_rax_mem(&buf, inst._arg1) ||
                        !sqjit_native_emit_imul_rax_i32(&buf, imm) ||
                        !sqjit_native_emit_mov_mem_rax(&buf, inst._arg0)) {
                        return false;
                    }
                }
                else {
                    if(!ensure_int_slot(inst._arg1) || !ensure_int_slot(inst._arg2) ||
                        !sqjit_native_emit_mov_rax_mem(&buf, inst._arg2) ||
                        !sqjit_native_emit_imul_rax_mem(&buf, inst._arg1) ||
                        !sqjit_native_emit_mov_mem_rax(&buf, inst._arg0)) {
                        return false;
                    }
                }
                slots[inst._arg0].kind = SQ_JIT_SLOT_INT;
                slots[inst._arg0].stack_object_reg = -1;
                slots[inst._arg0].literal_object_index = -1;
                slots[inst._arg0].int_materialized = true;
                slots[inst._arg0].float_materialized = false;
                slots[inst._arg0].known_const = false;
                break;
                }
            case _OP_DIV: case _OP_MOD: {
                if(inst.op == _OP_DIV && (slot_is_observed_float(inst._arg2) || slot_is_observed_float(inst._arg1))) {
                    if(!emit_float_binary(ip, (SQOpcode)inst.op, inst._arg0, inst._arg2, inst._arg1)) return false;
                    break;
                }
                if(!emit_integer_divmod(proto,analysis,ip,buf,ensure_int_slot,uses_write_log,
                    guard_fail_relocs,nguard_fail_relocs)) return false;
                slots[inst._arg0].MarkScalar(SQ_JIT_SLOT_INT, true);
                break;
            }
            case _OP_NEG:
                if(!emit_numeric_negation(buf, inst, slots, slot_is_observed_float(inst._arg1),
                    false, ensure_int_slot, ensure_float_slot)) return false;
                break;
            case _OP_BITW:
            case _OP_BWNOT:
                if(!emit_integer_bitwise(proto, analysis, ip, buf, ensure_int_slot) ||
                    !mark_int_slot(inst._arg0)) return false;
                break;
            case _OP_INCL:
            case _OP_PINCL:
                if(!emit_local_increment(buf, inst, slots, numeric_scratch, slot_is_observed_float(inst._arg1),
                    false, ensure_int_slot, ensure_float_slot)) return false;
                break;
            case _OP_JMP: {
                SQInteger patch_offset = 0;
                SQInteger target_ip = ip + 1 + sqjit_signed_arg1(inst);
                const SQInteger fast = temps.Backedge(ip, target_ip);
                if(target_ip < 0 || target_ip > proto->_ninstructions ||
                    !float_loops.Jump(target_ip, buf, &patch_offset) ||
                    !(fast >= 0 ? sqjit_native_patch_i32(&buf, patch_offset, fast - patch_offset - 4) :
                        sqjit_native_record_reloc(relocs, &nrelocs, 512, patch_offset, target_ip))) {
                    return false;
                }
                break;
            }
            case _OP_CMP:
            case _OP_NOT: {
                if(!emit_predicate(inst, buf, numeric_scratch, slots, slot_is_observed_float,
                    float_operand, ensure_int_slot) || !mark_bool_slot(inst._arg0)) return false;
                break;
            }
            case _OP_AND:
            case _OP_OR:
                // An aliased short-circuit result already holds the original operand on the taken edge.
                if(inst._arg0 != inst._arg2) return false;
                // fall through
            case _OP_JZ: {
                const SQJitNativeJcc condition = inst.op == _OP_OR ? SQ_JIT_JCC_NE : SQ_JIT_JCC_E;
                SQInteger patch_offset = 0;
                SQInteger target_ip = ip + 1 + sqjit_signed_arg1(inst);
                IntegerSelect select;
                if(inst.op == _OP_JZ && !recursive &&
                   select.match(proto, ip, analysis, buf, slots)) {
                    if(!select.emit(buf, inst._arg0)) return false;
                    // Both arms define only integers. Keep the original
                    // type-flow graph even though the machine code is linear.
                    for(++ip; ip<select.join; ++ip) {
                        const auto &op = proto->_instructions[ip];
                        if(op.op != _OP_JMP) slots[op._arg0].MarkScalar(SQ_JIT_SLOT_INT,true);
                        typeflow.Record(ip,slots);
                    }
                    --ip;
                    continue;
                }
                if((slots[inst._arg0].kind != SQ_JIT_SLOT_BOOL && !ensure_int_slot(inst._arg0)) ||
                    target_ip < 0 || target_ip > proto->_ninstructions ||
                    !sqjit_native_emit_mov_rax_mem(&buf, inst._arg0) ||
                    !sqjit_native_emit_cmp_rax_i32(&buf, 0) ||
                    !float_loops.Condition(ip, buf, condition, &patch_offset) ||
                    !sqjit_native_record_reloc(relocs, &nrelocs, 512, patch_offset, target_ip)) {
                    return false;
                }
                break;
            }
            case _OP_JCMP: {
                SQJitNativeJcc jcc;
                SQInteger patch_offset = 0;
                SQInteger target_ip = ip + 1 + sqjit_signed_arg1(inst);
                if(target_ip < 0 || target_ip > proto->_ninstructions) {
                    return false;
                }
                if(!emit_comparison_branch(inst, buf, sqjit_context(proto->_sharedstate), numeric_scratch,
                    journal, slots, slot_is_observed_float, float_operand, ensure_int_slot, jcc,
                    guard_fail_relocs, nguard_fail_relocs, temps, ip, ip_to_offset) ||
                    !float_loops.Condition(ip, buf, jcc, &patch_offset) ||
                    !sqjit_native_record_reloc(relocs, &nrelocs, 512, patch_offset, target_ip)) return false;
                break;
            }
            case _OP_THROW: {
                // Scalar replacement has no externally visible writes. A
                // failed virtual-array bound check replays the original code.
                if(!native->_scalarized) return false;
                SQInteger patch = 0;
                if(!sqjit_native_emit_jmp_placeholder(&buf,&patch) ||
                    !sqjit_native_record_reloc(guard_fail_relocs,&nguard_fail_relocs,
                        MAX_FUNC_STACKSIZE+512,patch,-1)) return false;
                break;
            }
            case SQJIT_OP_TOFLOAT: case SQJIT_OP_MATH: {
                // Only the guarded scalar inliner can introduce these calls.
                if(!native->_scalarized || recursive) return false;
                const auto *spec = inst.op == SQJIT_OP_MATH ?
                    sq_native_math_spec((SQNativeMathKind)inst._arg3) : nullptr;
                if(inst.op == SQJIT_OP_MATH && !spec) return false;
                SQInteger lhs = float_operand(inst._arg1, numeric_scratch);
                SQInteger rhs = spec && spec->nargs == 2 ? float_operand(inst._arg2, numeric_scratch+1) : -1;
                if(lhs < 0 || !sqjit_native_emit_mov_xmm0_local_float(&buf, lhs)) return false;
                if(spec) {
                    if(spec->nargs == 2 && (rhs < 0 || !sqjit_native_emit_mov_xmm1_local_float(&buf, rhs))) return false;
                    if(!sqjit_native_emit_scalar_math(buf,*spec)) return false;
                }
                if(!sqjit_native_emit_mov_local_float_xmm0(&buf, inst._arg0) || !mark_float_slot(inst._arg0)) return false;
                break;
            }
            case SQJIT_OP_CAUGHT:
                if(!native->_scalarized || !native->_caught_output || recursive ||
                    !ensure_int_slot(inst._arg0) ||
                    !sqjit_native_emit_mov_rax_mem(&buf,inst._arg0) ||
                    !sqjit_native_emit_mov_out_value_rax(&buf,sizeof(SQObjectPtr)) ||
                    !sqjit_native_emit_mov_out_type_i32(&buf,OT_INTEGER,sizeof(SQObjectPtr))) return false;
                break;
            case SQJIT_OP_CELL_GET: case SQJIT_OP_CELL_SET: {
                const bool store=inst.op==SQJIT_OP_CELL_SET;
                if(!native->_scalarized || recursive || inst._arg2 < proto->_nparameters ||
                    !ensure_int_slot(inst._arg1) || (store && !ensure_int_slot(inst._arg0))) return false;
                for(SQInteger n=inst._arg2;n<inst._arg2+inst._arg3;++n) {
                    if(!ensure_int_slot(n)) return false;
                    if(store) slots[n].MarkScalar(SQ_JIT_SLOT_INT,true);
                }
                SQInteger miss;
                if(!sqjit_native_emit_mov_rax_mem(&buf,inst._arg1) ||
                    !sqjit_native_emit_cmp_rax_i32(&buf,inst._arg3) ||
                    !sqjit_native_emit_jcc_placeholder(&buf,SQ_JIT_JCC_AE,&miss) ||
                    !sqjit_native_record_reloc(guard_fail_relocs,&nguard_fail_relocs,MAX_FUNC_STACKSIZE+512,miss,-1) ||
                    (store && !sqjit_native_emit_mov_rcx_mem(&buf,inst._arg0)) ||
                    !sqjit_native_emit_indexed_cell(&buf,inst._arg2,store)) return false;
                if(!store && (!sqjit_native_emit_mov_mem_rax(&buf,inst._arg0) || !mark_int_slot(inst._arg0))) return false;
                break;
            }
            case SQJIT_OP_SELF_CALL:
                if(!recursive) return false;
                for(SQInteger n=1;n<inst._arg2;++n)
                    if(!ensure_int_slot(inst._arg1+n)) return false;
                if(!self.invoke(inst,guard_fail_relocs,nguard_fail_relocs) ||
                    (!inst._arg3 && !mark_int_slot(inst._arg0))) return false;
                break;
            case _OP_RETURN:
                if(recursive) {
                    if(inst._arg0==255 || !ensure_int_slot(inst._arg1) ||
                        !sqjit_native_emit_mov_rax_mem(&buf,inst._arg1) || !self.finish(false)) return false;
                    break;
                }
                if(inst._arg0 == 0xFF) {
                    if(!sqjit_native_emit_mov_rax_imm64(&buf,0) ||
                        !sqjit_native_emit_mov_out_value_rax(&buf) ||
                        !sqjit_native_emit_mov_out_type_i32(&buf,OT_NULL)) return false;
                }
                else if(slots[inst._arg1].kind == SQ_JIT_SLOT_BOOL) {
                    if(!sqjit_native_emit_mov_rax_mem(&buf, inst._arg1) ||
                        !sqjit_native_emit_mov_out_value_rax(&buf) ||
                        !sqjit_native_emit_mov_out_type_i32(&buf, OT_BOOL)) return false;
                }
                else if(slot_is_float(inst._arg1)) {
                    if(!ensure_float_slot(inst._arg1) ||
                        !sqjit_native_emit_store_out_float_from_local(&buf, inst._arg1)) {
                        return false;
                    }
                }
                else if(slots[inst._arg1].kind == SQ_JIT_SLOT_STACK_OBJECT &&
                    slots[inst._arg1].stack_object_reg >= 0) {
                    if(!emit_return_stack_object(slots[inst._arg1].stack_object_reg)) {
                        return false;
                    }
                }
                else {
                    if(!ensure_int_slot(inst._arg1) ||
                        !sqjit_native_emit_mov_rax_mem(&buf, inst._arg1) ||
                        !sqjit_native_emit_store_out_integer_from_rax(&buf)) {
                        return false;
                    }
                }
                if(!journal.Close(buf, false) || !finish_proto(buf,SQ_JIT_NATIVE_RETURNED)) return false;
                break;
            default:
                return attempt.Reject(ip, SQ_JIT_REJECT_OPCODE, "unsupported opcode");
        }
        const auto target = analysis.facts[ip].target;
        if(target > ip && target < proto->_ninstructions && !analysis.facts[target-1].fallthrough &&
           branch_types[target].empty()) {
            for(SQInteger n=0; n<proto->_stacksize; ++n) {
                if(!analysis.live_in[target].test(n)) continue;
                const auto &slot = slots[n];
                if(((slot.kind == SQ_JIT_SLOT_INT || slot.kind == SQ_JIT_SLOT_BOOL) && slot.int_materialized) ||
                    (slot.kind == SQ_JIT_SLOT_FLOAT && slot.float_materialized))
                    branch_types[target].emplace_back(n, slot.kind);
            }
        }
        typeflow.Record(ip, slots);
    }
    if(!typeflow.Validate(proto, entry_stack))
        return attempt.Reject(-1, SQ_JIT_REJECT_OTHER, "incompatible scalar types at branch join");

    ip_to_offset[proto->_ninstructions] = buf.size;
    const SQInteger inner_fail_offset = buf.size;
    if(recursive && !self.finish(true)) return false;
    SQInteger guard_fail_offset = buf.size;
    if(!journal.Close(buf, true)) return false;
    if(!checked_store_result && !finish_proto(buf,SQ_JIT_NATIVE_GUARD_FAILED)) return false;

    // A SET expression can return an arbitrary tagged value. If a private
    // scalar representation guards out, restore the speculative effects and
    // try the canonical representation with the original operands.
    if((!shadow_misses.empty() || checked_store_result) &&
        !emit_checked_retry(buf, shadow_misses, proto, native->_code, -1)) return false;

    for(SQInteger n = 0; n < nrelocs; n++) {
        SQInteger target_offset = ip_to_offset[relocs[n].target_ip];
        if(target_offset < 0) {
            return false;
        }
        SQInteger rel = target_offset - (relocs[n].patch_offset + 4);
        if(!sqjit_native_patch_i32(&buf, relocs[n].patch_offset, rel)) {
            return false;
        }
    }
    for(SQInteger n = 0; n < nguard_fail_relocs; n++) {
        SQInteger dest = recursive && n>=self.inner_guards ? inner_fail_offset : guard_fail_offset;
        SQInteger rel = dest - (guard_fail_relocs[n].patch_offset + 4);
        if(!sqjit_native_patch_i32(&buf, guard_fail_relocs[n].patch_offset, rel)) {
            return false;
        }
    }

    if(!buf.FinishFloatPool() || !native->_code.Install(buf.Bytes(), buf.size, dependencies))
        return attempt.Reject(-1, SQ_JIT_REJECT_RESOURCE, "executable memory installation failed");
    // The float entry publishes only live slots and clears borrowed scratch.
    native->_stack_live_slots = guarded_float_method ? proto->_nparameters : stack_live_slots;
    native->_stack_storage_slots = proto->_stacksize;
    return true;
}

bool sqjit_backend_loop_find_region(SQFunctionProto *proto, SQInteger header_ip,
    SQInteger *start_ip, SQInteger *end_ip, SQInteger *exit_ip)
{
    if(!proto || header_ip < 0 || header_ip >= proto->_ninstructions) {
        return false;
    }

    const SQInstruction &header = proto->_instructions[header_ip];
    if(header.op != _OP_JCMP && header.op != _OP_JZ) {
        return false;
    }

    SQInteger candidate_exit = header_ip + 1 + sqjit_signed_arg1(header);
    if(candidate_exit <= header_ip || candidate_exit > proto->_ninstructions ||
        candidate_exit - header_ip > 512) {
        return false;
    }

    for(SQInteger ip = header_ip + 1; ip < candidate_exit; ip++) {
        const SQInstruction &inst = proto->_instructions[ip];
        SQInteger target_ip = ip + 1 + sqjit_signed_arg1(inst);
        if(inst.op == _OP_JMP && target_ip >= 0 && target_ip <= header_ip) {
            *start_ip = target_ip;
            *end_ip = ip;
            *exit_ip = candidate_exit;
            return true;
        }
    }

    return false;
}

static bool sqjit_loop_instruction_reads_int_slot(const SQInstruction &inst, SQInteger slot)
{
    switch(inst.op) {
        case _OP_MOVE:
        case _OP_BWNOT:
        case _OP_NOT:
        case _OP_NEG:
            return inst._arg1 == slot;
        case _OP_DMOVE:
            return inst._arg1 == slot || (inst._arg3 != inst._arg0 && inst._arg3 == slot);
        case _OP_CALL:
        case _OP_TAILCALL:
            return slot > inst._arg2 && slot < inst._arg2 + inst._arg3;
        case _OP_ADD:
        case _OP_SUB:
        case _OP_MUL:
        case _OP_DIV:
        case _OP_MOD:
        case _OP_BITW:
            return inst._arg1 == slot || inst._arg2 == slot;
        case _OP_PINCL:
        case _OP_INCL:
            return inst._arg1 == slot;
        case _OP_JCMP:
            return inst._arg0 == slot || inst._arg2 == slot;
        case _OP_CMP:
            return inst._arg1 == slot || inst._arg2 == slot;
        case _OP_AND:
        case _OP_OR:
            return inst._arg2 == slot;
        case _OP_JZ:
            return inst._arg0 == slot;
        case _OP_EQ:
        case _OP_NE:
            return inst._arg2 == slot || (inst._arg3 == 0 && inst._arg1 == slot);
        case _OP_GET:
            return inst._arg2 == slot;
        case _OP_COMPARITH:
            return inst._arg2 == slot || (inst._arg1 & 0xffff) == slot;
        case _OP_SET:
            return inst._arg3 == slot;
        case _OP_RETURN:
            return inst._arg0 != 0xFF && inst._arg1 == slot;
        default:
            return false;
    }
}

// Two loop-carried buffers can exchange ownership in their actual VM slots.
// Keep their addresses stable for every indexed access and journal the swap
// with the heap writes, so a later guard can replay the original iteration.
struct ArraySwap {
    SQInteger first = -1, last = -1;
    SQInteger temporary = -1, left = -1, right = -1;
    SQSlotSet roots;

    // Decode three assignments in their actual VM order. DMOVE's second
    // assignment reads the result of the first. No branch may enter between them.
    bool Match(SQFunctionProto *proto, SQObjectPtr *entry, const SQBytecodeAnalysis &analysis,
        SQInteger header, SQInteger end, SQInteger at)
    {
        SQInteger dst[3], src[3], count = 0, next = at;
        while(count < 3 && next < end) {
            const SQInstruction &ins = proto->_instructions[next];
            if((ins.op != _OP_MOVE && ins.op != _OP_DMOVE) ||
                (next != at && analysis.leaders[next])) return false;
            dst[count] = ins._arg0;
            src[count++] = ins._arg1;
            if(ins.op == _OP_DMOVE) {
                if(count == 3) return false;
                dst[count] = ins._arg2;
                src[count++] = ins._arg3;
            }
            ++next;
        }
        if(count != 3) return false;
        const SQInteger temp = dst[0], a = src[0], b = src[1];
        if(dst[1] != a || dst[2] != b || src[2] != temp || temp == a || temp == b || a == b ||
            sq_type(entry[a]) != OT_ARRAY || sq_type(entry[b]) != OT_ARRAY ||
            analysis.live_in[next].test(temp)) return false;

        for(SQInteger ip = header; ip <= end; ++ip) {
            if(ip >= at && ip < next) continue;
            const SQInstruction &ins = proto->_instructions[ip];
            const SQBytecodeFacts &f = analysis.facts[ip];
            // Native scalar operations, raw indexed accesses and branches have
            // no callbacks. The two buffer slots may only be used as receivers.
            const bool get = ins.op == _OP_GET, getk = ins.op == _OP_GETK, set = ins.op == _OP_SET;
            if(!sqjit_native_scalar_opcode((SQOpcode)ins.op) && !get && !getk && !set &&
                ins.op != _OP_AND && ins.op != _OP_OR && ins.op != _OP_JZ &&
                ins.op != _OP_JCMP && ins.op != _OP_JMP) return false;
            for(SQInteger root : {a, b}) {
                if(f.writes.test(root)) return false;
                if(!f.reads.test(root)) continue;
                if(getk && ins._arg2 == root) continue;
                if((get || set) && ins._arg1 == root && ins._arg2 != root &&
                    (!set || ins._arg3 != root)) continue;
                return false;
            }
            // A compiler can reuse the temporary as an integer before or after
            // the swap. Every such assignment also publishes to its real slot.
            if(f.writes.test(temp) && ins.op != _OP_LOADINT &&
                ins.op != _OP_INCL && ins.op != _OP_PINCL) return false;
        }
        first = at; last = next - 1;
        temporary = temp; left = a; right = b;
        roots.set(left); roots.set(right);
        return true;
    }
};

static SQInteger snapshot_array_swap(SQInteger *slot, SQObjectPtr *stack,
    SQInteger temporary, SQInteger left, SQInteger right)
{
    if(sq_type(stack[left]) != OT_ARRAY || sq_type(stack[right]) != OT_ARRAY) return SQ_JIT_NATIVE_GUARD_FAILED;
    const SQObjectPtr &value = stack[temporary];
    if(ISREFCOUNTED(sq_type(value)) && (sq_type(value) != OT_ARRAY ||
        (_array(value) != _array(stack[left]) && _array(value) != _array(stack[right]))))
        return SQ_JIT_NATIVE_GUARD_FAILED;
    // Both buffers keep an independent VM owner throughout every permutation.
    // The temporary can only contain a nonowner or one of those same buffers.
    // Their entry snapshots suffice for any number of swaps and integer writes.
    SQJitWriteLog *log = sqjit_write_log_ensure(slot);
    return log && log->RecordStackSlot(&stack[temporary]) && log->RecordStackSlot(&stack[left]) &&
        log->RecordStackSlot(&stack[right]) ? SQ_JIT_NATIVE_RETURNED : SQ_JIT_NATIVE_GUARD_FAILED;
}

static void swap_array_slots(SQObjectPtr *stack, SQInteger temporary, SQInteger left, SQInteger right)
{
    stack[temporary] = stack[left];
    _Swap(stack[left], stack[right]);
}

static void store_swap_integer(SQObjectPtr *stack, SQInteger slot, SQInteger value)
{
    stack[slot] = value;
}

static bool compile_loop(SQFunctionProto *proto, SQObjectPtr *entry_stack,
    SQClosure *closure, SQInteger start_ip, SQInteger header_ip, SQInteger end_ip, SQInteger exit_ip,
    SQJitCode *code, SQJitCompileAttempt &attempt)
{
    if(!proto || !entry_stack || !code || start_ip < 0 || header_ip < start_ip || end_ip < header_ip || end_ip >= proto->_ninstructions ||
        exit_ip <= header_ip || exit_ip >= proto->_ninstructions ||
        proto->_stacksize <= 0 || proto->_stacksize > MAX_FUNC_STACKSIZE ||
        end_ip - start_ip > 512) {
        return attempt.Reject(-1, SQ_JIT_REJECT_INVALID_BYTECODE, "invalid compilation bounds or unsupported function shape");
    }

    SQBytecodeAnalysis analysis;
    if(!analysis.Build(proto->_instructions, proto->_ninstructions, proto->_stacksize))
        return attempt.Reject(-1, SQ_JIT_REJECT_INVALID_BYTECODE, "invalid bytecode operands or control flow");

    if(compile_counted_loop(proto, entry_stack, closure, start_ip, header_ip, end_ip, exit_ip, *code, analysis))
        return true;

    // The scalar tier can rematerialize an unconditional literal prefix.
    // Other entries must use the VM state at the branch itself.
    for(SQInteger ip = start_ip; ip < header_ip; ++ip) {
        const SQOpcode op = (SQOpcode)proto->_instructions[ip].op;
        if(analysis.leaders[ip + 1] ||
            (op != _OP_LOADINT && op != _OP_LOADFLOAT && op != _OP_LOADBOOL))
            return compile_baseline(proto, analysis, start_ip, header_ip, end_ip, exit_ip, *code, attempt);
    }

    std::vector<SQInteger> ip_to_offset(proto->_ninstructions + 1, -1);
    SQJitNativeReloc relocs[512];
    SQInteger nrelocs = 0;
    SQJitNativeReloc exit_relocs[128];
    SQInteger nexit_relocs = 0;
    SQJitNativeReloc guard_fail_relocs[MAX_FUNC_STACKSIZE + 512];
    SQInteger nguard_fail_relocs = 0;
    SQJitTypeFlow typeflow(analysis, start_ip, end_ip, proto->_stacksize);
    SQJitSlotState slots[MAX_FUNC_STACKSIZE];
    for(SQInteger n = 0; n < MAX_FUNC_STACKSIZE; n++) {
        slots[n].kind = SQ_JIT_SLOT_STACK_OBJECT;
        slots[n].stack_object_reg = n;
        slots[n].literal_object_index = -1;
        slots[n].int_materialized = false;
        slots[n].float_materialized = false;
        slots[n].known_const = false;
        slots[n].entry_loaded = false;
        slots[n].dirty = false;
        slots[n].const_value = 0;
        slots[n].float_const_value = 0;
    }

    SQJitNativeCodeBuffer buf;
    std::vector<SQObjectPtr> dependencies;
    buf.size = 0;
    buf.pool_floats = true;
    assign_scalar_registers(proto, entry_stack, analysis, buf);

    bool uses_write_log = false;
    for(SQInteger ip = start_ip; ip <= end_ip; ip++) {
        const auto op = proto->_instructions[ip].op;
        if(op == _OP_SET || op == _OP_COMPARITH || op == _OP_PREPCALL) {
            uses_write_log = true;
            break;
        }
    }

    ArraySwap swap;
    if(start_ip == header_ip && exit_ip == end_ip + 1 && analysis.facts[header_ip].target == exit_ip &&
        proto->_instructions[end_ip].op == _OP_JMP && analysis.facts[end_ip].target == header_ip) {
        for(SQInteger ip = header_ip + 1; ip + 1 < end_ip; ++ip) {
            const SQOpcode op = (SQOpcode)proto->_instructions[ip].op;
            if((op == _OP_MOVE || op == _OP_DMOVE) && swap.Match(proto, entry_stack, analysis, header_ip, end_ip, ip)) {
                uses_write_log = true;
                break;
            }
        }
    }

    // Reserved slots must stay outside the emitter's pinned slots 1..3.
    const SQInteger closure_slot = proto->_stacksize > 3 ? proto->_stacksize : 4;
    const SQInteger write_log_slot = closure_slot + 1;
    bool has_calls = false;
    for(SQInteger ip = 0; ip < proto->_ninstructions; ++ip)
        has_calls = has_calls || proto->_instructions[ip].op == _OP_CALL || proto->_instructions[ip].op == _OP_TAILCALL;
    SQInteger closure_parameter;
    SQInteger leaf_scratch_slots = SQJitX64Calls::LeafScratchSlots(proto, entry_stack, analysis,
        start_ip, end_ip, closure_parameter, closure);
    // Register retention pays for inlined scalar chains; helper-heavy math
    // regressed when every call forced the cache to spill. Keep it scoped.
    buf.cache_floats = (leaf_scratch_slots > 0 || !has_calls) && !uses_write_log;
    SQJitVirtualArrayPlan virtual_arrays;
    virtual_arrays.Build(proto, analysis, start_ip, end_ip);
    ComparisonTemps temps(proto, analysis, start_ip, header_ip, end_ip, closure_parameter);
    const bool branches = temps.HasBranches();
    const bool needs_journal = uses_write_log || branches;
    SQInteger last_reserved_slot = has_calls ? closure_slot + 3 + leaf_scratch_slots : needs_journal ? write_log_slot : closure_slot;
    const SQInteger virtual_base = last_reserved_slot + 1;
    last_reserved_slot += virtual_arrays.slots;
    const SQInteger numeric_scratch = last_reserved_slot + 1;
    last_reserved_slot += 2;
    SQJitMemberPlan member_plan;
    member_plan.Build(proto, entry_stack, analysis, start_ip, end_ip);
    const SQInteger member_base = last_reserved_slot + 1;
    last_reserved_slot += member_plan.Words();
    static_assert(alignof(SQJitWriteLog) <= sizeof(SQInteger), "native frame alignment");
    // Captures can escape through exception unwinding, even when the normal
    // exit's bytecode never reads the slot again. OSR also publishes parameters.
    SQSlotSet published = analysis.live_in[exit_ip] | sqjit_x64_captured_locals(proto);
    for(SQInteger n = 0; n < proto->_nparameters && n < proto->_stacksize; ++n) published.set(n);
    SQSlotSet canonical = swap.roots;
    if(swap.first >= 0) canonical.set(swap.temporary);
    published &= ~canonical; // Swaps already update the physical VM slots.
    SQSlotSet private_slots = closure_parameter >= 0 ? ~published : SQSlotSet();
    // PREPCALLK can leave a copy of the invariant receiver in a dead
    // argument slot. A straight-line body may use it for scalar scratch
    // first, provided the last assignment always restores that receiver.
    // The entry guard checks identity, and slot zero keeps it alive.
    SQSlotSet receivers;
    if(has_calls && (sq_type(entry_stack[0]) == OT_TABLE || sq_type(entry_stack[0]) == OT_ARRAY)) {
        SQSlotSet other_writes, final_receivers;
        bool straight = !uses_write_log && start_ip == header_ip &&
            analysis.facts[header_ip].target == exit_ip && analysis.facts[end_ip].target == start_ip;
        for(SQInteger ip = start_ip; ip <= end_ip; ++ip) {
            const auto &i = proto->_instructions[ip];
            const auto &facts = analysis.facts[ip];
            if(ip > header_ip && ip < end_ip && (facts.target >= 0 || !facts.fallthrough)) straight = false;
            final_receivers &= ~facts.writes;
            if(i.op == _OP_PREPCALLK && i._arg2 == 0 && i._arg3 != i._arg0) {
                receivers.set(i._arg3);
                final_receivers.set(i._arg3);
                other_writes.set(i._arg0);
            } else other_writes |= facts.writes;
        }
        if(other_writes.test(0) || receivers.test(0)) receivers.reset();
        if(straight) other_writes &= ~final_receivers;
        receivers &= ~(published | canonical | other_writes);
        private_slots |= receivers;
        // A guarded, non-owning scratch slot that cannot be observed after
        // the loop needs neither a per-iteration type tag nor a final store.
        if(straight) for(SQInteger slot = 0; slot < proto->_stacksize; ++slot)
            if(!published.test(slot) && !ISREFCOUNTED(sq_type(entry_stack[slot]))) private_slots.set(slot);
    }
    // Record the last materialized scalar tag on the path actually taken.
    // Eight tags fit in one machine word. Zero means no assignment executed.
    SQSlotSet tracked;
    for(SQInteger ip = start_ip; ip <= end_ip; ++ip) tracked |= analysis.facts[ip].kills;
    tracked &= ~(published | canonical | private_slots);
    const SQInteger exit_tag_base = last_reserved_slot + 1;
    if(tracked.any()) last_reserved_slot += (proto->_stacksize + 7) / 8;
    const SQInteger temp_type_slot = branches ? ++last_reserved_slot : -1;
    if(needs_journal) last_reserved_slot += (sizeof(SQJitWriteLog) + sizeof(SQInteger) - 1) / sizeof(SQInteger);
    const NativeJournalFrame journal = {uses_write_log, write_log_slot, last_reserved_slot, temp_type_slot};
    SQInteger frame_size = (last_reserved_slot + 1) * (SQInteger)sizeof(SQInteger);
    frame_size = ((frame_size + 15) & ~(SQInteger)15) + 8;

    if(!sqjit_native_emit_push_rbp(&buf) ||
        !sqjit_native_emit_push_abi_preserved_arg_regs(&buf) ||
        !sqjit_native_emit_push_r12(&buf) ||
        !sqjit_native_emit_push_r13(&buf) ||
        !sqjit_native_emit_push_rbx(&buf) ||
        !sqjit_native_emit_push_r14(&buf) ||
        !sqjit_native_emit_push_r15(&buf) ||
        !sqjit_native_emit_mov_rbp_rsp(&buf) ||
        !sqjit_native_emit_alloc_frame(&buf, frame_size) ||
        !sqjit_native_emit_mov_r12_rsi(&buf) ||
        !sqjit_native_emit_mov_r13_rdi(&buf) ||
        !sqjit_native_emit_mov_rax_arg3(&buf) ||
        !sqjit_native_emit_mov_local_mem_rax(&buf, closure_slot)) {
        return false;
    }
    if(sqjit_diag_trace_enabled(proto)) {
        scprintf(_SC("[sqjit] compiling loop region '%s' ip %d..%d branch %d exit %d\n"),
            (sq_type(proto->_name) == OT_STRING ? _stringval(proto->_name) : _SC("<anonymous>")), (SQInt32)start_ip, (SQInt32)end_ip,
            (SQInt32)header_ip, (SQInt32)exit_ip);
    }

    auto emit_guard_fail_jump = [&]() -> bool {
        SQInteger patch_offset = 0;
        return sqjit_native_emit_jcc_keep_floats(&buf, SQ_JIT_JCC_NE, &patch_offset) &&
            sqjit_native_record_reloc(guard_fail_relocs, &nguard_fail_relocs,
                MAX_FUNC_STACKSIZE + 512, patch_offset, -1);
    };

    std::vector<SQInteger> shadow_misses;
    if(!emit_shadow_write_guards(proto, analysis, start_ip, end_ip,
        proto->_stacksize, buf, shadow_misses, private_slots, canonical, receivers)) return false;

    if(tracked.any()) for(SQInteger n = 0; n < proto->_stacksize; n += 8)
        if(!sqjit_native_emit_mov_mem_imm32(&buf, exit_tag_base + n / 8, 0)) return false;
    auto exit_tag_disp = [&](SQInteger n) { return sqjit_native_slot_disp(exit_tag_base + n / 8) + n % 8; };
    auto compare_exit_tag = [&](SQInteger n, SQJitSlotKind kind) {
        // cmp byte [rbp+disp],imm8
        return sqjit_native_emit_u8(&buf, 0x80) && sqjit_native_emit_u8(&buf, 0xbd) &&
            sqjit_native_emit_i32(&buf, exit_tag_disp(n)) && sqjit_native_emit_u8(&buf, kind);
    };
    SQSlotSet pending_writes;
    unsigned exit_tags[MAX_FUNC_STACKSIZE] = {};
    auto record_exit_tags = [&]() {
        if(pending_writes.none()) return true;
        for(SQInteger n = 0; n < proto->_stacksize; ++n) {
            if(!pending_writes.test(n)) continue;
            auto &slot = slots[n];
            // An immediate-only integer still needs a payload if this path
            // publishes it over an old VM owner at the common exit.
            if(slot.kind == SQ_JIT_SLOT_INT && slot.known_const && !slot.int_materialized) {
                if(!sqjit_native_emit_mov_mem_integer(&buf, n, slot.const_value)) return false;
                slot.int_materialized = true;
            }
            SQJitSlotKind tag = SQ_JIT_SLOT_STACK_OBJECT;
            if(((slot.kind == SQ_JIT_SLOT_INT || slot.kind == SQ_JIT_SLOT_BOOL) && slot.int_materialized) ||
                (slot.kind == SQ_JIT_SLOT_FLOAT && slot.float_materialized && !buf.cache_floats) ||
                (uses_write_log && (slot.kind == SQ_JIT_SLOT_ARRAY_PTR || slot.kind == SQ_JIT_SLOT_STRING_PTR))) tag = slot.kind;
            // mov byte [rbp+disp],imm8 preserves arithmetic flags and registers.
            if(!sqjit_native_emit_u8(&buf, 0xc6) || !sqjit_native_emit_u8(&buf, 0x85) ||
                !sqjit_native_emit_i32(&buf, exit_tag_disp(n)) || !sqjit_native_emit_u8(&buf, tag)) return false;
            exit_tags[n] |= 1u << tag;
        }
        pending_writes.reset();
        return true;
    };
    if(!journal.Open(buf, sqjit_context(proto->_sharedstate))) return false;

    if(swap.first >= 0 && (!sqjit_native_emit_lea_rdi_mem(&buf, write_log_slot) ||
        !sqjit_native_emit_mov_rsi_r13(&buf) || !sqjit_native_emit_mov_rdx_i64(&buf, swap.temporary) ||
        !sqjit_native_emit_mov_rcx_imm64(&buf, swap.left) || !sqjit_native_emit_mov_r8_i64(&buf, swap.right) ||
        !sqjit_native_emit_mov_rax_ptr(&buf, (const void *)snapshot_array_swap) ||
        !sqjit_native_emit_call_rax(&buf) || !sqjit_native_emit_cmp_rax_i32(&buf, SQ_JIT_NATIVE_RETURNED) ||
        !emit_guard_fail_jump())) return false;


    auto load_literal_slot = [&](SQInteger dst, SQInteger literal_index, bool materialize_int) -> bool {
        if(dst < 0 || dst >= MAX_FUNC_STACKSIZE ||
            literal_index < 0 || literal_index >= proto->_nliterals) {
            return false;
        }
        if(sq_type(proto->_literals[literal_index]) == OT_INTEGER) {
            SQInteger value = _integer(proto->_literals[literal_index]);
            if(materialize_int && !sqjit_native_emit_mov_mem_integer(&buf, dst, value)) {
                return false;
            }
            slots[dst].kind = SQ_JIT_SLOT_INT;
            slots[dst].int_materialized = materialize_int;
            slots[dst].float_materialized = false;
            slots[dst].known_const = true;
            slots[dst].const_value = value;
        }
        else if(sq_type(proto->_literals[literal_index]) == OT_FLOAT) {
            SQFloat value = _float(proto->_literals[literal_index]);
            if(!sqjit_native_emit_mov_local_float_const(&buf, dst, value)) {
                return false;
            }
            slots[dst].kind = SQ_JIT_SLOT_FLOAT;
            slots[dst].int_materialized = false;
            slots[dst].float_materialized = true;
            slots[dst].known_const = true;
            slots[dst].float_const_value = value;
        }
        else if(sq_type(proto->_literals[literal_index]) == OT_STRING) {
            if(!sqjit_native_emit_mov_rax_ptr(&buf, _string(proto->_literals[literal_index])) ||
                !sqjit_native_emit_mov_mem_rax(&buf, dst)) return false;
            slots[dst].MarkScalar(SQ_JIT_SLOT_INT, true);
            slots[dst].kind = SQ_JIT_SLOT_STRING_PTR;
            slots[dst].literal_object_index = literal_index;
        }
        else {
            slots[dst].kind = SQ_JIT_SLOT_LITERAL_OBJECT;
            slots[dst].int_materialized = false;
            slots[dst].float_materialized = false;
            slots[dst].known_const = false;
            slots[dst].literal_object_index = literal_index;
            slots[dst].stack_object_reg = -1;
            slots[dst].dirty = true;
            return true;
        }
        slots[dst].stack_object_reg = -1;
        if(slots[dst].kind != SQ_JIT_SLOT_STRING_PTR) slots[dst].literal_object_index = -1;
        slots[dst].dirty = true;
        return true;
    };

    auto ensure_int_slot = [&](SQInteger slot) -> bool {
        if(slot < 0 || slot >= MAX_FUNC_STACKSIZE) {
            return false;
        }
        if(slots[slot].kind == SQ_JIT_SLOT_INT) {
            if(!slots[slot].int_materialized) {
                if(!slots[slot].known_const || !sqjit_native_emit_mov_mem_integer(&buf, slot, slots[slot].const_value)) {
                    return false;
                }
                slots[slot].int_materialized = true;
            }
            return true;
        }
        if(slots[slot].kind != SQ_JIT_SLOT_STACK_OBJECT || slots[slot].stack_object_reg < 0) {
            return false;
        }
        if(!sqjit_native_emit_cmp_stack_type_i32(&buf, slots[slot].stack_object_reg, OT_INTEGER) ||
            !emit_guard_fail_jump() ||
            !sqjit_native_emit_mov_rax_stack_value(&buf, slots[slot].stack_object_reg) ||
            !sqjit_native_emit_mov_mem_rax(&buf, slot)) {
            return false;
        }
        slots[slot].kind = SQ_JIT_SLOT_INT;
        slots[slot].stack_object_reg = -1;
        slots[slot].literal_object_index = -1;
        slots[slot].int_materialized = true;
        slots[slot].float_materialized = false;
        slots[slot].known_const = false;
        slots[slot].entry_loaded = true;
        return true;
    };

    auto ensure_float_slot = [&](SQInteger slot) -> bool {
        if(slot < 0 || slot >= MAX_FUNC_STACKSIZE) {
            return false;
        }
        if(slots[slot].kind == SQ_JIT_SLOT_FLOAT) {
            if(!slots[slot].float_materialized) {
                if(!slots[slot].known_const ||
                    !sqjit_native_emit_mov_local_float_const(&buf, slot, slots[slot].float_const_value)) {
                    return false;
                }
                slots[slot].float_materialized = true;
            }
            return true;
        }
        if(slots[slot].kind != SQ_JIT_SLOT_STACK_OBJECT || slots[slot].stack_object_reg < 0) {
            return false;
        }
        if(!sqjit_native_emit_cmp_stack_type_i32(&buf, slots[slot].stack_object_reg, OT_FLOAT) ||
            !emit_guard_fail_jump() ||
            !sqjit_native_emit_mov_xmm0_stack_float_value(&buf, slots[slot].stack_object_reg) ||
            !sqjit_native_emit_mov_local_float_xmm0(&buf, slot)) {
            return false;
        }
        slots[slot].kind = SQ_JIT_SLOT_FLOAT;
        slots[slot].stack_object_reg = -1;
        slots[slot].literal_object_index = -1;
        slots[slot].int_materialized = false;
        slots[slot].float_materialized = true;
        slots[slot].known_const = false;
        slots[slot].entry_loaded = true;
        return true;
    };

    auto ensure_bool_slot = [&](SQInteger slot) -> bool {
        if(slot < 0 || slot >= proto->_stacksize) return false;
        if(slots[slot].kind == SQ_JIT_SLOT_BOOL) return true;
        if(slots[slot].kind != SQ_JIT_SLOT_STACK_OBJECT || slots[slot].stack_object_reg < 0 ||
            !sqjit_native_emit_cmp_stack_type_i32(&buf, slots[slot].stack_object_reg, OT_BOOL) ||
            !emit_guard_fail_jump() ||
            !sqjit_native_emit_mov_rax_stack_value(&buf, slots[slot].stack_object_reg) ||
            !sqjit_native_emit_mov_mem_rax(&buf, slot)) return false;
        slots[slot].kind = SQ_JIT_SLOT_BOOL;
        slots[slot].stack_object_reg = slots[slot].literal_object_index = -1;
        slots[slot].int_materialized = slots[slot].entry_loaded = true;
        slots[slot].float_materialized = slots[slot].known_const = false;
        return true;
    };

    auto mark_int_slot = [&](SQInteger slot) -> bool {
        if(slot == 0xFF) return true;
        if(slot < 0 || slot >= proto->_stacksize) return false;
        slots[slot].MarkScalar(SQ_JIT_SLOT_INT, true);
        return true;
    };

    auto mark_float_slot = [&](SQInteger slot) -> bool {
        if(slot == 0xFF) return true;
        if(slot < 0 || slot >= proto->_stacksize) return false;
        slots[slot].MarkScalar(SQ_JIT_SLOT_FLOAT, true);
        return true;
    };

    auto mark_bool_slot = [&](SQInteger slot) -> bool {
        if(!mark_int_slot(slot)) return false;
        if(slot != 0xFF) slots[slot].kind = SQ_JIT_SLOT_BOOL;
        return true;
    };

    auto copy_bool_slot = [&](SQInteger dst, SQInteger src) -> bool {
        return dst == 0xFF ||
            (src >= 0 && src < proto->_stacksize && slots[src].kind == SQ_JIT_SLOT_BOOL &&
             sqjit_native_emit_mov_rax_mem(&buf, src) &&
             sqjit_native_emit_mov_mem_rax(&buf, dst) && mark_bool_slot(dst));
    };

    auto copy_int_slot = [&](SQInteger dst, SQInteger src) -> bool {
        if(dst == 0xFF) {
            return true;
        }
        if(dst < 0 || dst >= MAX_FUNC_STACKSIZE || !ensure_int_slot(src) ||
            !sqjit_native_emit_mov_rax_mem(&buf, src) ||
            !sqjit_native_emit_mov_mem_rax(&buf, dst) ||
            !mark_int_slot(dst)) {
            return false;
        }
        slots[dst].entry_loaded = slots[dst].entry_loaded || slots[src].entry_loaded;
        slots[dst].known_const = slots[src].known_const;
        slots[dst].const_value = slots[src].const_value;
        return true;
    };

    auto copy_float_slot = [&](SQInteger dst, SQInteger src) -> bool {
        if(dst == 0xFF) {
            return true;
        }
        if(dst < 0 || dst >= MAX_FUNC_STACKSIZE || !ensure_float_slot(src) ||
            !sqjit_native_emit_copy_float(&buf, dst, src) ||
            !mark_float_slot(dst)) {
            return false;
        }
        slots[dst].entry_loaded = slots[dst].entry_loaded || slots[src].entry_loaded;
        slots[dst].known_const = slots[src].known_const;
        slots[dst].float_const_value = slots[src].float_const_value;
        return true;
    };

    auto slot_is_observed_float = [&](SQInteger slot) -> bool {
        return slot >= 0 && slot < MAX_FUNC_STACKSIZE &&
            ((slots[slot].kind == SQ_JIT_SLOT_FLOAT) ||
            (slots[slot].kind == SQ_JIT_SLOT_STACK_OBJECT && slots[slot].stack_object_reg >= 0 &&
                sq_type(entry_stack[slots[slot].stack_object_reg]) == OT_FLOAT));
    };

    auto emit_table_set_integer_literal = [&](SQInteger target, SQInteger base, SQInteger literal_index, SQInteger value) -> bool {
        if(!uses_write_log || base < 0 || base >= MAX_FUNC_STACKSIZE ||
            literal_index < 0 || literal_index >= proto->_nliterals ||
            value < 0 || value >= MAX_FUNC_STACKSIZE ||
            slots[base].kind != SQ_JIT_SLOT_STACK_OBJECT || slots[base].stack_object_reg < 0 ||
            !ensure_int_slot(value)) {
            return false;
        }
        SQInteger patch_offset = 0;
        return sqjit_native_emit_lea_rdi_mem(&buf, write_log_slot) &&
            sqjit_native_emit_mov_rsi_r13(&buf) &&
            sqjit_native_emit_mov_rdx_i64(&buf, slots[base].stack_object_reg) &&
            sqjit_native_emit_mov_rcx_imm64(&buf, (SQInteger)(intptr_t)&proto->_literals[literal_index]) &&
            sqjit_native_emit_mov_r8_mem(&buf, value) &&
            sqjit_native_emit_mov_rax_ptr(&buf, (const void *)sqjit_helper_table_set_integer_logged) &&
            sqjit_native_emit_call_rax(&buf) &&
            sqjit_native_emit_test_rax_rax(&buf) &&
            sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_E, &patch_offset) &&
            sqjit_native_record_reloc(guard_fail_relocs, &nguard_fail_relocs,
                MAX_FUNC_STACKSIZE + 512, patch_offset, -1) &&
            copy_int_slot(target, value);
    };

    auto emit_table_set_float_literal = [&](SQInteger target, SQInteger base, SQInteger literal_index, SQInteger value) -> bool {
        if(!uses_write_log || base < 0 || base >= MAX_FUNC_STACKSIZE ||
            literal_index < 0 || literal_index >= proto->_nliterals ||
            value < 0 || value >= MAX_FUNC_STACKSIZE ||
            slots[base].kind != SQ_JIT_SLOT_STACK_OBJECT || slots[base].stack_object_reg < 0 ||
            !ensure_float_slot(value)) {
            return false;
        }
        SQInteger patch_offset = 0;
        return sqjit_native_emit_lea_rdi_mem(&buf, write_log_slot) &&
            sqjit_native_emit_mov_rsi_r13(&buf) &&
            sqjit_native_emit_mov_rdx_i64(&buf, slots[base].stack_object_reg) &&
            sqjit_native_emit_mov_rcx_imm64(&buf, (SQInteger)(intptr_t)&proto->_literals[literal_index]) &&
            sqjit_native_emit_lea_r8_mem(&buf, value) &&
            sqjit_native_emit_mov_rax_ptr(&buf, (const void *)sqjit_helper_table_set_float_logged) &&
            sqjit_native_emit_call_rax(&buf) &&
            sqjit_native_emit_test_rax_rax(&buf) &&
            sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_E, &patch_offset) &&
            sqjit_native_record_reloc(guard_fail_relocs, &nguard_fail_relocs,
                MAX_FUNC_STACKSIZE + 512, patch_offset, -1) &&
            copy_float_slot(target, value);
    };

    auto emit_outer_get_integer = [&](SQInteger dst, SQInteger outer_index) -> bool {
        if(dst < 0 || dst >= MAX_FUNC_STACKSIZE || outer_index < 0 ||
            outer_index >= proto->_noutervalues) {
            return false;
        }
        SQInteger patch_offset = 0;
        if(!sqjit_native_emit_mov_rdi_mem(&buf, closure_slot) ||
            !sqjit_native_emit_mov_rsi_i64(&buf, outer_index) ||
            !sqjit_native_emit_lea_rdx_mem(&buf, dst) ||
            !sqjit_native_emit_mov_rax_ptr(&buf, (const void *)sqjit_helper_outer_get_integer) ||
            !sqjit_native_emit_call_rax(&buf) ||
            !sqjit_native_emit_test_rax_rax(&buf) ||
            !sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_E, &patch_offset) ||
            !sqjit_native_record_reloc(guard_fail_relocs, &nguard_fail_relocs,
                MAX_FUNC_STACKSIZE + 512, patch_offset, -1) ||
            !sqjit_native_sync_pinned_slot_from_local(&buf, dst) ||
            !mark_int_slot(dst)) {
            return false;
        }
        slots[dst].entry_loaded = true;
        return true;
    };

    auto emit_outer_get_float = [&](SQInteger dst, SQInteger outer_index) -> bool {
        if(dst < 0 || dst >= MAX_FUNC_STACKSIZE || outer_index < 0 ||
            outer_index >= proto->_noutervalues) {
            return false;
        }
        SQInteger patch_offset = 0;
        if(!sqjit_native_emit_mov_rdi_mem(&buf, closure_slot) ||
            !sqjit_native_emit_mov_rsi_i64(&buf, outer_index) ||
            !sqjit_native_emit_lea_rdx_mem(&buf, dst) ||
            !sqjit_native_emit_mov_rax_ptr(&buf, (const void *)sqjit_helper_outer_get_float) ||
            !sqjit_native_emit_call_rax(&buf) ||
            !sqjit_native_emit_test_rax_rax(&buf) ||
            !sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_E, &patch_offset) ||
            !sqjit_native_record_reloc(guard_fail_relocs, &nguard_fail_relocs,
                MAX_FUNC_STACKSIZE + 512, patch_offset, -1) ||
            !mark_float_slot(dst)) {
            return false;
        }
        slots[dst].entry_loaded = true;
        return true;
    };

    auto record_branch = [&](SQInteger patch_offset, SQInteger target_ip) -> bool {
        if(target_ip == exit_ip) {
            return sqjit_native_record_reloc(exit_relocs, &nexit_relocs, 128, patch_offset, target_ip);
        }
        if(target_ip < start_ip || target_ip > end_ip) {
            return false;
        }
        return sqjit_native_record_reloc(relocs, &nrelocs, 512, patch_offset, target_ip);
    };

    auto slot_is_float = [&](SQInteger slot) -> bool {
        return slot >= 0 && slot < MAX_FUNC_STACKSIZE && slots[slot].kind == SQ_JIT_SLOT_FLOAT;
    };

    auto float_operand = [&](SQInteger slot, SQInteger scratch) -> SQInteger {
        if(slot_is_observed_float(slot)) return ensure_float_slot(slot) ? slot : -1;
        if(!ensure_int_slot(slot) || !sqjit_native_emit_mov_rax_mem(&buf,slot) ||
            !sqjit_native_emit_convert_rax_float(&buf) ||
            !sqjit_native_emit_mov_local_float_xmm0(&buf,scratch)) return -1;
        return scratch; // Preserve the original integer slot and its tag.
    };
    auto emit_float_binary = [&](SQOpcode op, SQInteger dst, SQInteger left, SQInteger right) -> bool {
        // Integer/integer division retains truncating interpreter semantics.
        if(!slot_is_observed_float(left) && !slot_is_observed_float(right)) return false;
        SQInteger lhs = float_operand(left,numeric_scratch);
        SQInteger rhs = float_operand(right,numeric_scratch+1);
        if(dst < 0 || dst >= MAX_FUNC_STACKSIZE || lhs < 0 || rhs < 0 ||
            !sqjit_native_emit_mov_xmm0_local_float(&buf, lhs) ||
            !sqjit_native_emit_float_op_xmm0_local(&buf, op, rhs) ||
            !sqjit_native_emit_mov_local_float_xmm0(&buf, dst) ||
            !mark_float_slot(dst)) {
            return false;
        }
        slots[dst].entry_loaded = slots[dst].entry_loaded || slots[left].entry_loaded || slots[right].entry_loaded;
        return true;
    };

    bool defined_in_loop[MAX_FUNC_STACKSIZE];
    bool read_in_loop[MAX_FUNC_STACKSIZE];
    bool preload_slot[MAX_FUNC_STACKSIZE];
    std::vector<bool> unused_receivers;
    if(closure_parameter >= 0) unused_receivers.resize(end_ip - start_ip + 1);
    for(SQInteger n = 0; n < MAX_FUNC_STACKSIZE; n++) {
        defined_in_loop[n] = false;
        read_in_loop[n] = false;
        preload_slot[n] = false;
    }
    for(SQInteger ip = start_ip; ip <= end_ip; ip++) {
        attempt.SetIP(ip);
        const SQInstruction &inst = proto->_instructions[ip];
        if(closure_parameter >= 0 && unused_callback_receiver(proto, analysis, ip, end_ip, closure_parameter)) {
            unused_receivers[ip - start_ip] = true;
        }
        const bool unused_receiver = closure_parameter >= 0 && unused_receivers[ip - start_ip];
        for(SQInteger slot = 0; slot < proto->_stacksize; slot++) {
            if(unused_receiver ? inst.op == _OP_DMOVE && inst._arg3 == slot :
                sqjit_loop_instruction_reads_int_slot(inst, slot)) {
                read_in_loop[slot] = true;
                if(!defined_in_loop[slot]) {
                    preload_slot[slot] = true;
                }
            }
        }
        for(SQInteger slot = 0; slot < proto->_stacksize; slot++) {
            if(analysis.facts[ip].writes.test(slot)) {
                defined_in_loop[slot] = true;
            }
        }
    }
    SQJitSlotKind exit_entry_kind[MAX_FUNC_STACKSIZE] = {};
    for(SQInteger slot = 0; slot < proto->_stacksize; slot++) {
        // A zero-trip loop must preserve its live-out values. Also initialize
        // values assigned only on some body paths before any native exit.
        bool live_out = published.test(slot);
        if(defined_in_loop[slot] && live_out) preload_slot[slot] = true;
        if(read_in_loop[slot] && analysis.live_in[start_ip].test(slot)) {
            preload_slot[slot] = true;
        }
        if(!preload_slot[slot] || swap.roots.test(slot)) {
            continue;
        }
        if(sq_type(entry_stack[slot]) == OT_FLOAT) {
            if(!ensure_float_slot(slot)) {
                return false;
            }
        }
        else if(sq_type(entry_stack[slot]) == OT_INTEGER) {
            if(!ensure_int_slot(slot)) {
                return false;
            }
        }
        else if(sq_type(entry_stack[slot]) == OT_BOOL) {
            if(!ensure_bool_slot(slot)) return false;
        }
        else {
            return false;
        }
        if(live_out) exit_entry_kind[slot] = slots[slot].kind;
    }

    SQJitX64Memory memory(proto, entry_stack, buf, dependencies, slots, analysis, end_ip, true,
        ensure_int_slot, [&](SQJitNativeJcc condition) {
            SQInteger patch = 0;
            return sqjit_native_emit_jcc_keep_floats(&buf, condition, &patch) &&
                sqjit_native_record_reloc(guard_fail_relocs, &nguard_fail_relocs,
                    MAX_FUNC_STACKSIZE + 512, patch, -1);
        }, &virtual_arrays, virtual_base, ensure_float_slot, &member_plan, member_base);

    SQJitX64Calls calls(proto, entry_stack, buf, dependencies, slots, closure_slot, true,
        ensure_int_slot, ensure_float_slot, emit_guard_fail_jump, leaf_scratch_slots, closure_parameter);
    if(!member_plan.fields.empty()) calls.RequireStableHeap();
    if(!calls.HoistGuards(analysis, start_ip, end_ip, closure) ||
        !memory.HoistArrayGuards(start_ip) || !memory.HoistMembers()) return false;

    calls.SetPrivateSlots(private_slots);
    if(!uses_write_log && calls.HasMath()) buf.cache_floats = true;
    SQJitX64FloatLoops float_loops(proto, analysis, start_ip, end_ip, buf.cache_floats);

    for(SQInteger ip = start_ip; ip <= end_ip; ip++) {
        if((analysis.leaders[ip] || analysis.facts[ip].target >= 0) && !record_exit_tags()) return false;
        // Constants from only one predecessor cannot describe a join. Any
        // delayed load is emitted on its own predecessor before the label.
        if(analysis.leaders[ip]) for(SQInteger n = 0; n < proto->_stacksize; ++n) {
            if(slots[n].kind == SQ_JIT_SLOT_STRING_PTR) slots[n].literal_object_index = -1;
            if(!slots[n].known_const) continue;
            if(slots[n].kind == SQ_JIT_SLOT_INT && !ensure_int_slot(n)) return false;
            if(slots[n].kind == SQ_JIT_SLOT_FLOAT && !ensure_float_slot(n)) return false;
            slots[n].known_const = false; slots[n].const_value = 0;
        }
        if(buf.cache_floats) for(SQInteger n=0; n<proto->_stacksize; ++n)
            if(private_slots.test(n) && !analysis.live_in[ip].test(n)) sqjit_native_discard_float_slot(&buf, n);
        sqjit_native_discard_float_slot(&buf, numeric_scratch);
        sqjit_native_discard_float_slot(&buf, numeric_scratch + 1);
        if(analysis.leaders[ip] && !float_loops.Enter(ip, buf, slots)) return false;
        ip_to_offset[ip] = buf.size;
        attempt.SetIP(ip);
        const SQInstruction &inst = proto->_instructions[ip];
        calls.Begin(inst);

        if(ip == swap.first) {
            if(!sqjit_native_emit_mov_rdi_r13(&buf) || !sqjit_native_emit_mov_rsi_i64(&buf, swap.temporary) ||
                !sqjit_native_emit_mov_rdx_i64(&buf, swap.left) || !sqjit_native_emit_mov_rcx_imm64(&buf, swap.right) ||
                !sqjit_native_emit_mov_rax_ptr(&buf, (const void *)swap_array_slots) ||
                !sqjit_native_emit_call_rax(&buf)) return false;
            slots[swap.temporary].Reset();
            slots[swap.temporary].kind = SQ_JIT_SLOT_STACK_OBJECT;
            slots[swap.temporary].stack_object_reg = swap.temporary;
            for(SQInteger move = ip; move <= swap.last; ++move) typeflow.Record(move, slots);
            ip = swap.last;
            continue;
        }
        switch(inst.op) {
            case _OP_DMOVE:
                if((!(closure_parameter >= 0 && unused_receivers[ip - start_ip]) &&
                    !(memory.CopyObject(inst._arg0, inst._arg1) || calls.CopyScalar(inst._arg0, inst._arg1))) ||
                    !(memory.CopyObject(inst._arg2, inst._arg3) || calls.CopyScalar(inst._arg2, inst._arg3)))
                    return attempt.Reject(ip, SQ_JIT_REJECT_OTHER, "unsupported paired scalar move");
                break;
            case _OP_PREPCALL: case _OP_PREPCALLK:
                if(!calls.Prepare(inst, start_ip, end_ip)) return attempt.Reject(ip, SQ_JIT_REJECT_CALL, "unsupported callee or receiver");
                break;
            case _OP_CALL:
            case _OP_TAILCALL:
                if(!calls.Call(inst, temps.Scalar(ip), temp_type_slot)) return attempt.Reject(ip, SQ_JIT_REJECT_CALL, "unsupported call arguments");
                break;
            case _OP_NEWOBJ:
                if(!memory.VirtualNew(ip)) return attempt.Reject(ip, SQ_JIT_REJECT_ARRAY, "array escapes scalar replacement");
                break;
            case _OP_APPENDARRAY:
                if(!memory.VirtualAppend(ip)) return attempt.Reject(ip, SQ_JIT_REJECT_ARRAY, "array element is not scalar");
                break;
            case _OP_LINE:
                break;
            case _OP_LOADINT: {
                SQInteger value = sqjit_loadint_value(inst);
                bool materialize_int = !sqjit_next_consumes_load_as_immediate(proto, analysis, ip, inst._arg0, end_ip);
                if(materialize_int && !sqjit_native_emit_mov_mem_imm32(&buf, inst._arg0, value)) {
                    return false;
                }
                slots[inst._arg0].kind = SQ_JIT_SLOT_INT;
                slots[inst._arg0].stack_object_reg = -1;
                slots[inst._arg0].literal_object_index = -1;
                slots[inst._arg0].int_materialized = materialize_int;
                slots[inst._arg0].float_materialized = false;
                slots[inst._arg0].known_const = true;
                slots[inst._arg0].const_value = value;
                slots[inst._arg0].dirty = true;
                break;
            }
            case _OP_LOADFLOAT: {
                SQFloat value;
                if(!sqjit_loadfloat_value(inst, &value) ||
                    !sqjit_native_emit_mov_local_float_const(&buf, inst._arg0, value)) {
                    return false;
                }
                slots[inst._arg0].kind = SQ_JIT_SLOT_FLOAT;
                slots[inst._arg0].stack_object_reg = -1;
                slots[inst._arg0].literal_object_index = -1;
                slots[inst._arg0].int_materialized = false;
                slots[inst._arg0].float_materialized = true;
                slots[inst._arg0].known_const = true;
                slots[inst._arg0].float_const_value = value;
                slots[inst._arg0].dirty = true;
                break;
            }
            case _OP_LOAD:
                if(!load_literal_slot(inst._arg0, inst._arg1,
                    !sqjit_next_consumes_load_as_immediate(proto, analysis, ip, inst._arg0, end_ip))) {
                    return false;
                }
                break;
            case _OP_DLOAD:
                if(!load_literal_slot(inst._arg0, inst._arg1,
                    !sqjit_next_consumes_load_as_immediate(proto, analysis, ip, inst._arg0, end_ip)) ||
                    !load_literal_slot(inst._arg2, inst._arg3,
                    !sqjit_next_consumes_load_as_immediate(proto, analysis, ip, inst._arg2, end_ip))) {
                    return false;
                }
                break;
            case _OP_GETOUTER:
                if(sqjit_observed_outer_value_type(closure, inst._arg1) == OT_FLOAT) {
                    if(!emit_outer_get_float(inst._arg0, inst._arg1)) {
                        return false;
                    }
                }
                else if(!emit_outer_get_integer(inst._arg0, inst._arg1)) {
                    return false;
                }
                break;
            case _OP_LOADBOOL:
                if(!sqjit_native_emit_mov_mem_imm32(&buf, inst._arg0, inst._arg1 != 0) ||
                    !mark_bool_slot(inst._arg0)) return false;
                break;
            case _OP_MOVE:
                if(!unused_receivers.empty() && unused_receivers[ip - start_ip]) break;
                if(slots[inst._arg1].kind == SQ_JIT_SLOT_ARRAY_PTR || slots[inst._arg1].kind == SQ_JIT_SLOT_STRING_PTR) {
                    if(!memory.CopyObject(inst._arg0, inst._arg1)) return false;
                }
                else if(slots[inst._arg1].kind == SQ_JIT_SLOT_BOOL) {
                    if(!copy_bool_slot(inst._arg0, inst._arg1)) return false;
                }
                else if(slots[inst._arg1].kind == SQ_JIT_SLOT_FLOAT) {
                    if(!copy_float_slot(inst._arg0, inst._arg1)) {
                        return false;
                    }
                }
                else if(!copy_int_slot(inst._arg0, inst._arg1)) {
                    return false;
                }
                break;
            case _OP_GET:
            case _OP_GETK: {
                SQInteger base = inst.op == _OP_GETK ? inst._arg2 : inst._arg1;
                SQInteger key = inst._arg2;
                SQInteger cached_key = inst.op == _OP_GETK ? inst._arg1 : member_plan.Key(ip, key);
                if(memory.HasMember(base, cached_key)) {
                    if(!memory.MemberGet(inst._arg0, base, cached_key)) return false;
                    break;
                }
                if(inst.op == _OP_GET && slots[key].kind == SQ_JIT_SLOT_STRING_PTR && slots[key].literal_object_index < 0) {
                    if(!memory.TableGet(inst._arg0, base, key)) return false;
                    break;
                }
                SQInteger literal = inst.op == _OP_GETK ? inst._arg1 :
                    (slots[key].kind == SQ_JIT_SLOT_LITERAL_OBJECT || slots[key].kind == SQ_JIT_SLOT_STRING_PTR) ? slots[key].literal_object_index : -1;
                if(literal >= 0) {
                    if(literal >= proto->_nliterals) return false;
                    if(sq_type(proto->_literals[literal]) == OT_INTEGER) {
                        if(!memory.ArrayGet(ip, inst._arg0, base, -1, true, _integer(proto->_literals[literal]))) return false;
                    }
                    else if(!memory.MemberGet(inst._arg0, base, literal)) return false;
                }
                else if(inst.op == _OP_GETK || !memory.ArrayGet(ip, inst._arg0, base, key,
                    slots[key].kind == SQ_JIT_SLOT_INT && slots[key].known_const, slots[key].const_value)) return false;
                break;
            }
            case _OP_COMPARITH:
                if(!memory.ArrayCompound(inst, write_log_slot))
                    return attempt.Reject(ip, SQ_JIT_REJECT_ARRAY, "unsupported compound array update");
                break;
            case _OP_SET:
                {
                    SQInteger literal = member_plan.Key(ip, inst._arg2);
                    if(memory.HasMember(inst._arg1, literal)) {
                        if(!uses_write_log || !memory.MemberSetLiteral(inst._arg0, inst._arg1,
                            literal, inst._arg3, write_log_slot)) return false;
                        break;
                    }
                }
                if(slots[inst._arg2].kind == SQ_JIT_SLOT_STRING_PTR) {
                    if(!uses_write_log) return false;
                    if(slots[inst._arg3].kind == SQ_JIT_SLOT_ARRAY_PTR || slots[inst._arg3].kind == SQ_JIT_SLOT_STRING_PTR) {
                        if(!memory.MemberSet(inst._arg0, inst._arg1, inst._arg2, inst._arg3, write_log_slot)) return false;
                    }
                    else if(slot_is_observed_float(inst._arg3) && slots[inst._arg2].literal_object_index >= 0) {
                        if(!emit_table_set_float_literal(inst._arg0, inst._arg1, slots[inst._arg2].literal_object_index, inst._arg3)) return false;
                    }
                    else if(!memory.TableSet(inst._arg0, inst._arg1, inst._arg2, inst._arg3, write_log_slot)) return false;
                    break;
                }
                if(slots[inst._arg2].kind == SQ_JIT_SLOT_LITERAL_OBJECT) {
                    SQInteger literal_index = slots[inst._arg2].literal_object_index;
                    if(literal_index < 0 || literal_index >= proto->_nliterals) {
                        return false;
                    }
                    if(sq_type(proto->_literals[literal_index]) == OT_INTEGER) {
                        if(slot_is_observed_float(inst._arg3)) {
                            if(!memory.ArraySet(inst._arg0, inst._arg1, -1, inst._arg3, write_log_slot, true, true, _integer(proto->_literals[literal_index]))) {
                                return false;
                            }
                        }
                        else if(!memory.ArraySet(inst._arg0, inst._arg1, -1, inst._arg3, write_log_slot, false, true, _integer(proto->_literals[literal_index]))) {
                            return false;
                        }
                    }
                    else if(slot_is_observed_float(inst._arg3)) {
                        if(!emit_table_set_float_literal(inst._arg0, inst._arg1,
                            literal_index, inst._arg3)) {
                            return false;
                        }
                    }
                    else if(!emit_table_set_integer_literal(inst._arg0, inst._arg1,
                        literal_index, inst._arg3)) {
                        return false;
                    }
                }
                else if(slots[inst._arg2].known_const) {
                    if(slot_is_observed_float(inst._arg3)) {
                        if(!memory.ArraySet(inst._arg0, inst._arg1, -1, inst._arg3, write_log_slot, true, true, slots[inst._arg2].const_value)) {
                            return false;
                        }
                    }
                    else if(!memory.ArraySet(inst._arg0, inst._arg1, -1, inst._arg3, write_log_slot, false, true, slots[inst._arg2].const_value)) {
                        return false;
                    }
                }
                else if(slot_is_observed_float(inst._arg3)) {
                    if(!memory.ArraySet(inst._arg0, inst._arg1, inst._arg2, inst._arg3, write_log_slot, true)) {
                        return false;
                    }
                }
                else if(!memory.ArraySet(inst._arg0, inst._arg1, inst._arg2, inst._arg3, write_log_slot, false)) {
                    return false;
                }
                break;
            case _OP_ADD: {
                if(slot_is_observed_float(inst._arg1) || slot_is_observed_float(inst._arg2)) {
                    if(!emit_float_binary((SQOpcode)inst.op, inst._arg0, inst._arg2, inst._arg1)) {
                        return false;
                    }
                    break;
                }
                SQInteger imm = 0;
                if(sqjit_previous_loads_int_const(proto, analysis, ip, inst._arg1, &imm) && sqjit_native_is_int32(imm)) {
                    if(!ensure_int_slot(inst._arg2) ||
                        !sqjit_native_emit_mov_rax_mem(&buf, inst._arg2) ||
                        !sqjit_native_emit_add_rax_i32(&buf, imm) ||
                        !sqjit_native_emit_mov_mem_rax(&buf, inst._arg0)) {
                        return false;
                    }
                    slots[inst._arg0].entry_loaded = slots[inst._arg0].entry_loaded || slots[inst._arg2].entry_loaded;
                }
                else if(sqjit_previous_loads_int_const(proto, analysis, ip, inst._arg2, &imm) && sqjit_native_is_int32(imm)) {
                    if(!ensure_int_slot(inst._arg1) ||
                        !sqjit_native_emit_mov_rax_mem(&buf, inst._arg1) ||
                        !sqjit_native_emit_add_rax_i32(&buf, imm) ||
                        !sqjit_native_emit_mov_mem_rax(&buf, inst._arg0)) {
                        return false;
                    }
                    slots[inst._arg0].entry_loaded = slots[inst._arg0].entry_loaded || slots[inst._arg1].entry_loaded;
                }
                else {
                    if(!ensure_int_slot(inst._arg1) || !ensure_int_slot(inst._arg2) ||
                        !sqjit_native_emit_mov_rax_mem(&buf, inst._arg2) ||
                        !sqjit_native_emit_add_rax_mem(&buf, inst._arg1) ||
                        !sqjit_native_emit_mov_mem_rax(&buf, inst._arg0)) {
                        return false;
                    }
                    slots[inst._arg0].entry_loaded = slots[inst._arg0].entry_loaded ||
                        slots[inst._arg1].entry_loaded || slots[inst._arg2].entry_loaded;
                }
                if(!mark_int_slot(inst._arg0)) {
                    return false;
                }
                break;
            }
            case _OP_SUB: {
                if(slot_is_observed_float(inst._arg1) || slot_is_observed_float(inst._arg2)) {
                    if(!emit_float_binary((SQOpcode)inst.op, inst._arg0, inst._arg2, inst._arg1)) {
                        return false;
                    }
                    break;
                }
                SQInteger imm = 0;
                if(sqjit_previous_loads_int_const(proto, analysis, ip, inst._arg1, &imm) && sqjit_native_is_int32(imm)) {
                    if(!ensure_int_slot(inst._arg2) ||
                        !sqjit_native_emit_mov_rax_mem(&buf, inst._arg2) ||
                        !sqjit_native_emit_sub_rax_i32(&buf, imm) ||
                        !sqjit_native_emit_mov_mem_rax(&buf, inst._arg0)) {
                        return false;
                    }
                    slots[inst._arg0].entry_loaded = slots[inst._arg0].entry_loaded || slots[inst._arg2].entry_loaded;
                }
                else {
                    if(!ensure_int_slot(inst._arg1) || !ensure_int_slot(inst._arg2) ||
                        !sqjit_native_emit_mov_rax_mem(&buf, inst._arg2) ||
                        !sqjit_native_emit_sub_rax_mem(&buf, inst._arg1) ||
                        !sqjit_native_emit_mov_mem_rax(&buf, inst._arg0)) {
                        return false;
                    }
                    slots[inst._arg0].entry_loaded = slots[inst._arg0].entry_loaded ||
                        slots[inst._arg1].entry_loaded || slots[inst._arg2].entry_loaded;
                }
                if(!mark_int_slot(inst._arg0)) {
                    return false;
                }
                break;
            }
            case _OP_MUL: {
                if(slot_is_observed_float(inst._arg1) || slot_is_observed_float(inst._arg2)) {
                    if(!emit_float_binary((SQOpcode)inst.op, inst._arg0, inst._arg2, inst._arg1)) {
                        return false;
                    }
                    break;
                }
                SQInteger imm = 0;
                if(sqjit_previous_loads_int_const(proto, analysis, ip, inst._arg1, &imm) && sqjit_native_is_int32(imm)) {
                    if(!ensure_int_slot(inst._arg2) ||
                        !sqjit_native_emit_mov_rax_mem(&buf, inst._arg2) ||
                        !sqjit_native_emit_imul_rax_i32(&buf, imm) ||
                        !sqjit_native_emit_mov_mem_rax(&buf, inst._arg0)) {
                        return false;
                    }
                    slots[inst._arg0].entry_loaded = slots[inst._arg0].entry_loaded || slots[inst._arg2].entry_loaded;
                }
                else if(sqjit_previous_loads_int_const(proto, analysis, ip, inst._arg2, &imm) && sqjit_native_is_int32(imm)) {
                    if(!ensure_int_slot(inst._arg1) ||
                        !sqjit_native_emit_mov_rax_mem(&buf, inst._arg1) ||
                        !sqjit_native_emit_imul_rax_i32(&buf, imm) ||
                        !sqjit_native_emit_mov_mem_rax(&buf, inst._arg0)) {
                        return false;
                    }
                    slots[inst._arg0].entry_loaded = slots[inst._arg0].entry_loaded || slots[inst._arg1].entry_loaded;
                }
                else {
                    if(!ensure_int_slot(inst._arg1) || !ensure_int_slot(inst._arg2) ||
                        !sqjit_native_emit_mov_rax_mem(&buf, inst._arg2) ||
                        !sqjit_native_emit_imul_rax_mem(&buf, inst._arg1) ||
                        !sqjit_native_emit_mov_mem_rax(&buf, inst._arg0)) {
                        return false;
                    }
                    slots[inst._arg0].entry_loaded = slots[inst._arg0].entry_loaded ||
                        slots[inst._arg1].entry_loaded || slots[inst._arg2].entry_loaded;
                }
                if(!mark_int_slot(inst._arg0)) {
                    return false;
                }
                break;
            }
            case _OP_DIV: case _OP_MOD: {
                if(inst.op == _OP_DIV && (slot_is_observed_float(inst._arg2) || slot_is_observed_float(inst._arg1))) {
                    if(!emit_float_binary((SQOpcode)inst.op, inst._arg0, inst._arg2, inst._arg1)) return false;
                    break;
                }
                const auto &divisor = entry_stack[inst._arg1];
                const SQInteger observed = !analysis.loop_written[header_ip].test(inst._arg1) &&
                    sq_type(divisor) == OT_INTEGER ? _integer(divisor) : 0;
                if(!emit_integer_divmod(proto,analysis,ip,buf,ensure_int_slot,uses_write_log,
                    guard_fail_relocs,nguard_fail_relocs,observed)) return false;
                slots[inst._arg0].entry_loaded = slots[inst._arg0].entry_loaded || slots[inst._arg2].entry_loaded;
                if(!mark_int_slot(inst._arg0)) return false;
                break;
            }
            case _OP_NEG:
                if(!emit_numeric_negation(buf, inst, slots, slot_is_observed_float(inst._arg1),
                    true, ensure_int_slot, ensure_float_slot)) return false;
                break;
            case _OP_BITW:
            case _OP_BWNOT:
                if(!emit_integer_bitwise(proto, analysis, ip, buf, ensure_int_slot) ||
                    !mark_int_slot(inst._arg0)) return false;
                break;
            case _OP_INCL:
            case _OP_PINCL:
                if(!emit_local_increment(buf, inst, slots, numeric_scratch, slot_is_observed_float(inst._arg1),
                    true, ensure_int_slot, ensure_float_slot)) return false;
                break;
            case _OP_EQ:
            case _OP_NE:
                // Materializing either operand uses RAX. Finish both guarded
                // loads before putting the left operand in the compare register.
                if(!ensure_int_slot(inst._arg2) ||
                    (inst._arg3 == 0 && !ensure_int_slot(inst._arg1)) ||
                    !sqjit_native_emit_mov_rax_mem(&buf, inst._arg2)) {
                    return false;
                }
                if(inst._arg3 != 0) {
                    if(inst._arg1 < 0 || inst._arg1 >= proto->_nliterals ||
                        sq_type(proto->_literals[inst._arg1]) != OT_INTEGER ||
                        !sqjit_native_is_int32(_integer(proto->_literals[inst._arg1])) ||
                        !sqjit_native_emit_cmp_rax_i32(&buf, _integer(proto->_literals[inst._arg1]))) {
                        return false;
                    }
                }
                else if(!sqjit_native_emit_cmp_rax_mem(&buf, inst._arg1)) {
                    return false;
                }
                if(!sqjit_native_emit_setcc_rax(&buf, inst.op == _OP_NE ? 0x95 : 0x94) ||
                    !sqjit_native_emit_mov_mem_rax(&buf, inst._arg0)) {
                    return false;
                }
                slots[inst._arg0].entry_loaded = slots[inst._arg0].entry_loaded ||
                    slots[inst._arg2].entry_loaded || (inst._arg3 == 0 && slots[inst._arg1].entry_loaded);
                if(!mark_bool_slot(inst._arg0)) {
                    return false;
                }
                break;
            case _OP_CMP:
            case _OP_NOT: {
                if(!emit_predicate(inst, buf, numeric_scratch, slots, slot_is_observed_float,
                    float_operand, ensure_int_slot) || !mark_bool_slot(inst._arg0)) return false;
                break;
            }
            case _OP_AND:
            case _OP_OR:
                // An aliased short-circuit result already holds the original operand on the taken edge.
                if(inst._arg0 != inst._arg2) return false;
                // fall through
            case _OP_JZ: {
                const SQJitNativeJcc condition = inst.op == _OP_OR ? SQ_JIT_JCC_NE : SQ_JIT_JCC_E;
                SQInteger patch_offset = 0;
                SQInteger target_ip = ip + 1 + sqjit_signed_arg1(inst);
                if((slots[inst._arg0].kind != SQ_JIT_SLOT_BOOL && !ensure_int_slot(inst._arg0)) ||
                    !sqjit_native_emit_mov_rax_mem(&buf, inst._arg0) ||
                    !sqjit_native_emit_cmp_rax_i32(&buf, 0) ||
                    !float_loops.Condition(ip, buf, condition, &patch_offset) ||
                    !record_branch(patch_offset, target_ip)) {
                    return false;
                }
                break;
            }
            case _OP_JCMP: {
                SQJitNativeJcc jcc;
                SQInteger patch_offset = 0;
                SQInteger target_ip = ip + 1 + sqjit_signed_arg1(inst);
                if(!emit_comparison_branch(inst, buf, sqjit_context(proto->_sharedstate), numeric_scratch,
                    journal, slots, slot_is_observed_float, float_operand, ensure_int_slot, jcc,
                    guard_fail_relocs, nguard_fail_relocs, temps, ip, ip_to_offset) ||
                    !float_loops.Condition(ip, buf, jcc, &patch_offset) ||
                    !record_branch(patch_offset, target_ip)) return false;
                break;
            }
            case _OP_JMP: {
                SQInteger patch_offset = 0;
                SQInteger target_ip = ip + 1 + sqjit_signed_arg1(inst);
                const SQInteger fast = temps.Backedge(ip, target_ip);
                if(!float_loops.Jump(target_ip, buf, &patch_offset) ||
                    !(fast >= 0 ? sqjit_native_patch_i32(&buf, patch_offset, fast - patch_offset - 4) :
                        record_branch(patch_offset, target_ip))) {
                    return false;
                }
                break;
            }
            default:
                return attempt.Reject(ip, SQ_JIT_REJECT_OPCODE, "unsupported opcode");
        }
        if(swap.first >= 0 && analysis.facts[ip].writes.test(swap.temporary)) {
            if(!ensure_int_slot(swap.temporary) || !sqjit_native_emit_mov_rdi_r13(&buf) ||
                !sqjit_native_emit_mov_rsi_i64(&buf, swap.temporary) || !sqjit_native_emit_mov_rdx_mem(&buf, swap.temporary) ||
                !sqjit_native_emit_mov_rax_ptr(&buf, (const void *)store_swap_integer) || !sqjit_native_emit_call_rax(&buf))
                return false;
        }
        pending_writes |= analysis.facts[ip].kills & tracked;
        typeflow.Record(ip, slots);
    }
    if(!record_exit_tags()) return false;
    if(!typeflow.Validate(proto, entry_stack, exit_ip, published))
        return attempt.Reject(-1, SQ_JIT_REJECT_OTHER, "incompatible scalar types at branch join");

    // Taken exits already spilled their registers. Only the fallthrough path
    // executes this final spill, and every predecessor now agrees on memory.
    if(!sqjit_native_flush_float_cache(&buf)) return false;
    SQInteger exit_offset = buf.size;
    // A never-written slot retains its actual VM value. When the last tag
    // differs from the epilogue representation, a dead slot can stay private
    // only if its physical value owns nothing. Finish all rollback-capable
    // checks and reference assignments before publishing scalar outputs.
    for(SQInteger n = 0; n < proto->_stacksize; ++n) {
        if(!tracked.test(n) || !exit_tags[n]) continue;
        const unsigned expected = slots[n].dirty && sqjit_scalar_type(slots[n].kind) != OT_NULL
            ? 1u << slots[n].kind : 0;
        const unsigned references = exit_tags[n] & ((1u << SQ_JIT_SLOT_ARRAY_PTR) | (1u << SQ_JIT_SLOT_STRING_PTR));
        if(exit_tags[n] & ~(expected | references)) {
            std::vector<SQInteger> acceptable;
            for(auto tag : {SQ_JIT_SLOT_UNKNOWN, SQ_JIT_SLOT_INT, SQ_JIT_SLOT_FLOAT, SQ_JIT_SLOT_BOOL,
                SQ_JIT_SLOT_ARRAY_PTR, SQ_JIT_SLOT_STRING_PTR}) {
                if(tag != SQ_JIT_SLOT_UNKNOWN && !(exit_tags[n] & (expected | references) & (1u << tag))) continue;
                SQInteger patch;
                if(!compare_exit_tag(n, tag) || !sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_E, &patch)) return false;
                acceptable.push_back(patch);
            }
            if(!test_stack_owner(buf, n) || !emit_guard_fail_jump()) return false;
            for(SQInteger patch : acceptable)
                if(!sqjit_native_patch_i32(&buf, patch, buf.size - patch - 4)) return false;
        }
        for(auto kind : {SQ_JIT_SLOT_ARRAY_PTR, SQ_JIT_SLOT_STRING_PTR}) {
            if(!(references & (1u << kind))) continue;
            SQInteger skip;
            if(!compare_exit_tag(n, kind) || !sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_NE, &skip) ||
                !sqjit_native_emit_mov_rdi_mem(&buf, write_log_slot) || !sqjit_native_emit_mov_rsi_r13(&buf) ||
                !sqjit_native_emit_mov_rdx_i64(&buf, n) || !sqjit_native_emit_mov_rcx_mem(&buf, n) ||
                !sqjit_native_emit_mov_rax_ptr(&buf, kind == SQ_JIT_SLOT_ARRAY_PTR ?
                    (const void *)publish_loop_reference<SQArray> : (const void *)publish_loop_reference<SQString>) ||
                !sqjit_native_emit_call_rax(&buf) || !sqjit_native_emit_cmp_rax_i32(&buf, SQ_JIT_NATIVE_RETURNED) ||
                !emit_guard_fail_jump() || !sqjit_native_patch_i32(&buf, skip, buf.size - skip - 4)) return false;
        }
        if(!(exit_tags[n] & expected)) private_slots.set(n);
    }
    for(SQInteger n = 0; n < proto->_stacksize; n++) {
        if(!slots[n].dirty || private_slots.test(n) || canonical.test(n)) {
            continue;
        }
        if(exit_entry_kind[n] != SQ_JIT_SLOT_UNKNOWN && exit_entry_kind[n] != slots[n].kind) {
            return attempt.Reject(exit_ip, SQ_JIT_REJECT_OTHER, "loop live-out changes entry type");
        }
        if(!slots[n].entry_loaded && !tracked.test(n)) {
            if(published.test(n)) {
                return false;
            }
            continue;
        }
        if(slots[n].kind != SQ_JIT_SLOT_FLOAT && slots[n].kind != SQ_JIT_SLOT_INT && slots[n].kind != SQ_JIT_SLOT_BOOL) {
            if(published.test(n)) return false;
            continue;
        }
        SQInteger skip = -1;
        if(tracked.test(n) && (!compare_exit_tag(n, slots[n].kind) ||
            !sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_NE, &skip))) return false;
        // Stack slots can still own objects from earlier interpreter work.
        // Assignment must release those references before changing the tag.
        // Integer locals may reside in a callee-saved register; spill before
        // passing their address to the assignment helper.
        if((slots[n].kind == SQ_JIT_SLOT_INT || slots[n].kind == SQ_JIT_SLOT_BOOL) &&
            (!sqjit_native_emit_mov_rax_mem(&buf, n) ||
             !sqjit_native_emit_mov_local_mem_rax(&buf, n))) return false;
        if(!sqjit_native_emit_mov_rdi_r13(&buf) ||
            !sqjit_native_emit_mov_rsi_i64(&buf, n) ||
            !sqjit_native_emit_lea_rdx_mem(&buf, n) ||
            !sqjit_native_emit_mov_rax_ptr(&buf, slots[n].kind == SQ_JIT_SLOT_FLOAT ?
                (const void *)sqjit_helper_store_stack_float :
                slots[n].kind == SQ_JIT_SLOT_BOOL ? (const void *)sqjit_helper_store_stack_bool :
                (const void *)sqjit_helper_store_stack_integer) ||
            !sqjit_native_emit_call_rax(&buf)) {
            return false;
        }
        if(skip >= 0 && !sqjit_native_patch_i32(&buf, skip, buf.size - skip - 4)) return false;
    }
    if(!sqjit_native_emit_mov_rax_imm64(&buf, exit_ip) ||
        !sqjit_native_emit_mov_out_rax(&buf) ||
        !journal.Close(buf, false) ||
        !sqjit_native_emit_mov_rsp_rbp(&buf) ||
        !sqjit_native_emit_pop_r15(&buf) ||
        !sqjit_native_emit_pop_r14(&buf) ||
        !sqjit_native_emit_pop_rbx(&buf) ||
        !sqjit_native_emit_pop_r13(&buf) ||
        !sqjit_native_emit_pop_r12(&buf) ||
        !sqjit_native_emit_pop_abi_preserved_arg_regs(&buf) ||
        !sqjit_native_emit_pop_rbp(&buf) ||
        !sqjit_native_emit_mov_eax_i32(&buf, SQ_JIT_NATIVE_RETURNED) ||
        !sqjit_native_emit_ret(&buf)) {
        return false;
    }

    SQInteger guard_fail_offset = buf.size;
    if(!journal.Close(buf, true) ||
        !sqjit_native_emit_mov_rsp_rbp(&buf) ||
        !sqjit_native_emit_pop_r15(&buf) ||
        !sqjit_native_emit_pop_r14(&buf) ||
        !sqjit_native_emit_pop_rbx(&buf) ||
        !sqjit_native_emit_pop_r13(&buf) ||
        !sqjit_native_emit_pop_r12(&buf) ||
        !sqjit_native_emit_pop_abi_preserved_arg_regs(&buf) ||
        !sqjit_native_emit_pop_rbp(&buf) ||
        !sqjit_native_emit_mov_eax_i32(&buf, SQ_JIT_NATIVE_GUARD_FAILED) ||
        !sqjit_native_emit_ret(&buf)) {
        return false;
    }

    if(!shadow_misses.empty() &&
        !emit_checked_retry(buf, shadow_misses, proto, *code, header_ip)) return false;

    for(SQInteger n = 0; n < nrelocs; n++) {
        SQInteger target_offset = ip_to_offset[relocs[n].target_ip];
        if(target_offset < 0) {
            return false;
        }
        SQInteger rel = target_offset - (relocs[n].patch_offset + 4);
        if(!sqjit_native_patch_i32(&buf, relocs[n].patch_offset, rel)) {
            return false;
        }
    }
    for(SQInteger n = 0; n < nexit_relocs; n++) {
        SQInteger rel = exit_offset - (exit_relocs[n].patch_offset + 4);
        if(!sqjit_native_patch_i32(&buf, exit_relocs[n].patch_offset, rel)) {
            return false;
        }
    }
    for(SQInteger n = 0; n < nguard_fail_relocs; n++) {
        SQInteger rel = guard_fail_offset - (guard_fail_relocs[n].patch_offset + 4);
        if(!sqjit_native_patch_i32(&buf, guard_fail_relocs[n].patch_offset, rel)) {
            return false;
        }
    }

    if(!buf.FinishFloatPool() || !code->Install(buf.Bytes(), buf.size, dependencies))
        return attempt.Reject(-1, SQ_JIT_REJECT_RESOURCE, "executable memory installation failed");
    return true;
}


bool sqjit_x64_try_arena(SQFunctionProto *proto, SQObjectPtr *stack, SQClosure *closure,
    SQJitNative *native)
{
    SQJitCompileAttempt attempt(proto, SQ_JIT_BACKEND_X64);
    return X64Arena().build(proto, stack, closure, native, attempt);
}

SQJitCompileResult sqjit_backend_compile_proto(SQFunctionProto *proto,
    SQObjectPtr *stack, SQClosure *closure, SQJitNative *native, bool allow_side_exits)
{
    SQJitCompileAttempt attempt(proto, SQ_JIT_BACKEND_X64);
    if(allow_side_exits && native && !native->_scalarized &&
        (try_initializer(proto, stack, closure, native) || try_factory(proto, stack, closure, native)))
        return attempt.Finish(true);
    if(native && !native->_scalarized && X64Arena().build(proto, stack, closure, native, attempt))
        return attempt.Finish(true);
    return attempt.Finish(compile_proto(proto, stack, closure, native, attempt));
}

SQJitCompileResult sqjit_backend_compile_loop(SQFunctionProto *proto,
    SQObjectPtr *stack, SQClosure *closure, SQInteger start, SQInteger header,
    SQInteger end, SQInteger exit, SQJitProto *jit, SQJitCode *destination)
{
    SQJitCompileAttempt attempt(proto, SQ_JIT_BACKEND_X64);
    if(destination && destination->Entry())
        return attempt.Finish(attempt.Reject(-1, SQ_JIT_REJECT_INVALID_BYTECODE, "loop destination must be empty"));
    return attempt.Finish(compile_loop(proto, stack, closure, start, header,
        end, exit, jit ? (destination ? destination : &jit->_first_loop.code) : NULL, attempt));
}
