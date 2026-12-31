// Native calls and loop entries for byte operations.
#include "sqpcheader.h"
#include "sqfuncproto.h"
#include "sqvm.h"
#include "sqclosure.h"
#include "sqarray.h"
#include "sqstring.h"
#include "sqmemberslot.h"
#include "sqjit.h"
#include "sqjit_context.h"
#include "sqjit_call_window.h"
#include "sqjit_backend.h"
#include "sqjit_intrinsics.h"
#include "sqjit_write_log.h"
#include "sqjit_diagnostics.h"
#include <cstring>

namespace {
SQInteger evaluate(SQObjectPtr *stack, SQObjectPtr *out, SQClosure *cl)
{
    if(!stack || !out || !cl || !cl->_function || !cl->_function->_jit ||
       !cl->_function->_byte_scan || sq_type(stack[1]) != OT_STRING)
        return SQ_JIT_NATIVE_GUARD_FAILED;
    auto p = cl->_function;
    const SQByteScan &scan = *p->_byte_scan;
    SQJitContext &ctx = sqjit_context(p->_sharedstate);
    if(ctx.active_vm && !SQJitWriteLog::CanReleaseInContext(ctx,ctx.active_vm->temp_reg))
        return SQ_JIT_NATIVE_GUARD_FAILED;
    if(scan.length_key >= 0 &&
       !sqjit_string_length_guard(cl, &p->_literals[scan.length_key])) return SQ_JIT_NATIVE_GUARD_FAILED;
    const SQString *str = _string(stack[1]);
    bool accepted;
    SQInteger inspected = 0;
    SQArray *accessed;
    if(!scan.Run(cl, str, accepted, inspected, accessed))
        return SQ_JIT_NATIVE_GUARD_FAILED;
    if(ctx.collect_stats) ctx.Diagnostics().total.byte_scan_skipped += inspected;
    *out = !str->_len ? scan.empty : (accepted ? scan.passed : scan.failed);
    return SQ_JIT_NATIVE_RETURNED;
}
}

bool sqjit_compile_byte_scan(SQFunctionProto *p, SQJitNative *native)
{
    if(!p || !p->_jit || !native || !SQByteScan::Get(p)) return false;
    native->_native_kind = SQ_JIT_NATIVE_BYTE_SCAN;
    native->_code.SetStub((void *)evaluate);
    return true;
}

namespace {
SQInteger load_word(SQObjectPtr *stack, SQObjectPtr *out, SQClosure *cl)
{
    if(!stack || !out || !cl || cl->_env || sq_type(stack[1]) != OT_STRING ||
       sq_type(stack[2]) != OT_INTEGER) return SQ_JIT_NATIVE_GUARD_FAILED;
    const auto p = cl->_function;
    const SQByteLoad load(p->_instructions[0]._arg3);
    const auto first = _integer(stack[2]);
    auto &ctx = sqjit_context(p->_sharedstate);
    if(first < 0 || first > _string(stack[1])->_len - load.width ||
       (ctx.active_vm && !SQJitWriteLog::CanReleaseInContext(ctx, ctx.active_vm->temp_reg)))
        return SQ_JIT_NATIVE_GUARD_FAILED;
    if(ctx.collect_stats) ctx.Diagnostics().total.byte_load_native += load.width;
    *out = load.Decode(_stringval(stack[1]) + first);
    return SQ_JIT_NATIVE_RETURNED;
}
}

bool sqjit_compile_byte_load(SQFunctionProto *p, SQJitNative *native)
{
    if(!p || !native || p->_nparameters != 3 || p->_varparams || p->_bgenerator ||
       p->_noutervalues || p->_ndefaultparams) return false;
    const auto *code = p->_instructions;
    if(p->_ninstructions < 8 || code[0].op != _OP_GET || !code[0]._arg3) return false;
    const SQByteLoad load(code[0]._arg3);
    if(p->_ninstructions != 2+6*(load.width-1)) return false;
    const auto &ret = code[p->_ninstructions-1];
    if(code[0]._arg0 != 3 || code[0]._arg1 != 1 || code[0]._arg2 != 2 ||
       code[load.little ? 1 : 3]._arg1 != 1 || code[load.little ? 2 : 4]._arg2 != 2 ||
       ret.op != _OP_RETURN || ret._arg0 != 1 || ret._arg1 != 3) return false;
    native->_native_kind = SQ_JIT_NATIVE_BYTE_LOAD;
    native->_code.SetStub((void *)load_word);
    return true;
}

namespace {
template<bool little>
SQUnsignedInteger fold(const SQChar *bytes, SQInteger first, SQInteger limit, SQUnsignedInteger result)
{
    for(SQInteger i = first; i < limit; ++i) {
        SQUnsignedInteger byte = (unsigned char)bytes[i-first];
        if(little) result |= byte << (8 * i);
        else result = (result << 8) | byte;
    }
    return result;
}

// Native loop for value = (value << 8) | bytes[cursor++] and
// value |= bytes[cursor++] << (8 * i). The receiver, accumulator,
// counter, limit and field literals all come from the bytecode.
template<bool little>
SQInteger fold_bytes(SQObjectPtr *stack, SQInteger *ip, SQClosure *closure)
{
    auto p = closure->_function;
    auto code = p->_instructions + *ip;
    const auto &read = code[little ? 1 : 3];
    const int scratch = code[1]._arg0;
    SQObjectPtr &owner = stack[read._arg2];
    SQObjectPtr &index = stack[code[0]._arg2], &bound = stack[code[0]._arg0];
    SQObjectPtr &value = stack[code[little ? 8 : 7]._arg0];
    auto &ctx = sqjit_context(p->_sharedstate);
    if(!ctx.active_vm || ctx.active_logs || sq_type(owner) != OT_INSTANCE ||
       sq_type(index) != OT_INTEGER || sq_type(bound) != OT_INTEGER ||
       sq_type(value) != OT_INTEGER) return SQ_JIT_NATIVE_GUARD_FAILED;

    const SQInteger first = _integer(index), limit = _integer(bound);
    if(first < 0 || first >= limit || limit > (SQInteger)sizeof(SQInteger))
        return SQ_JIT_NATIVE_GUARD_FAILED;
    auto data = sq_member_raw_slot(owner, p->_literals[read._arg1]);
    auto cursor = sq_member_raw_slot(owner, p->_literals[code[little ? 2 : 4]._arg1]);
    if(!data || sq_type(*data) != OT_STRING || !cursor || sq_type(*cursor) != OT_INTEGER)
        return SQ_JIT_NATIVE_GUARD_FAILED;
    const SQInteger pos = _integer(*cursor), count = limit - first;
    if(pos < 0 || pos > _string(*data)->_len - count) return SQ_JIT_NATIVE_GUARD_FAILED;

    if(!SQJitWriteLog::CanDiscardScratch(ctx, stack + scratch, little ? 2 : 3)) return SQ_JIT_NATIVE_GUARD_FAILED;

    const auto *bytes = _stringval(*data) + pos;
    const SQUnsignedInteger result = fold<little>(bytes, first, limit, (SQUnsignedInteger)_integer(value));

    // Publish the last iteration's temporaries, including the pre-increment
    // counter. GET leaves the string in temp_reg, released by the final JCMP.
    *cursor = pos + count;
    value = (SQInteger)result;
    index = limit;
    stack[scratch] = limit - 1;
    stack[scratch+1] = little ? 8*(limit-1) : (SQInteger)(unsigned char)bytes[count-1];
    if(!little) stack[scratch+2] = pos + count - 1;
    ctx.active_vm->temp_reg = false;
    *ip += 1 + code[0]._arg1;
    return SQ_JIT_NATIVE_RETURNED;
}
}

static bool matches_fold(SQFunctionProto *p, const SQJitProto::LoopRegion &r)
{
    if(sizeof(SQChar) != 1 || r.start < 0 || r.start != r.header || r.exit >= p->_ninstructions ||
       r.exit != r.end+1 || (r.end-r.header != 9 && r.end-r.header != 10)) return false;
    const bool little = r.end-r.header == 10;
    const auto *c = p->_instructions + r.header;
    const auto &test = c[0], &read = c[little ? 1 : 3], &key = c[little ? 2 : 4];
    const auto &merge = c[little ? 8 : 7], &increment = c[little ? 9 : 8];
    const int i = test._arg2, limit = test._arg0, base = read._arg2;
    const int n = merge._arg0, t = c[1]._arg0, load = little ? t : t+1;
    if(test.op != _OP_JCMP || test._arg3 != CMP_L || test._arg1 != r.exit-r.header-1 ||
       i >= t || limit >= t || n >= t || base >= t || i == limit || i == n || n == limit ||
       t + (little ? 2 : 3) > p->_stacksize) return false;
    auto literal = [p](SQInteger k) {
        return k >= 0 && k < p->_nliterals && sq_type(p->_literals[k]) == OT_STRING;
    };
    const auto &inc = c[little ? 3 : 5], &get = c[little ? 4 : 6];
    if(read.op != _OP_GETK || read._arg0 != load || !literal(read._arg1) ||
       key.op != _OP_LOAD || key._arg0 != load+1 || !literal(key._arg1) ||
       inc.op != _OP_PINC || inc._arg0 != load+1 || inc._arg1 != base ||
       inc._arg2 != load+1 || inc._arg3 != 1 ||
       get.op != _OP_GET || get._arg0 != load || get._arg1 != load || get._arg2 != load+1 ||
       increment.op != _OP_PINCL || increment._arg0 != t || increment._arg1 != i ||
       increment._arg3 != 1 || merge.op != _OP_BITW || merge._arg3 != BW_OR ||
       merge._arg1 != load || merge._arg2 != (little ? n : t)) return false;
    const auto &eight = c[little ? 5 : 1], &shift = c[little ? 7 : 2];
    if(eight.op != _OP_LOADINT || eight._arg1 != 8 || eight._arg0 != t + int(little) ||
       shift.op != _OP_BITW || shift._arg3 != BW_SHIFTL || shift._arg0 != t ||
       shift._arg1 != eight._arg0 || shift._arg2 != (little ? t : n)) return false;
    if(little && (c[6].op != _OP_MUL || c[6]._arg0 != t+1 ||
                  c[6]._arg1 != i || c[6]._arg2 != t+1)) return false;
    return c[r.end-r.header].op == _OP_JMP && c[r.end-r.header]._arg1 == r.header-r.end-1;
}

bool sqjit_compile_byte_fold(SQFunctionProto *p, const SQJitProto::LoopRegion &r, SQJitCode &out)
{
    if(!matches_fold(p, r)) return false;
    const bool little = r.end-r.header == 10;
    out.SetStub(little ? (void *)fold_bytes<true> : (void *)fold_bytes<false>);
    return true;
}

namespace {
// The compiler emits a shared range check for both operations:
//   if (count < 0 || count > end - pos) throw literal
// followed by either pos += count or a byte fold starting at zero.
enum class CursorOp { Advance, Big, Little };
constexpr int widthGuardSize = 5;

template<CursorOp op>
SQInteger checked_cursor(SQObjectPtr *stack, SQObjectPtr *out, SQClosure *cl)
{
    if(!stack || !out || !cl || cl->_env || sq_type(stack[0]) != OT_INSTANCE || sq_type(stack[1]) != OT_INTEGER)
        return SQ_JIT_NATIVE_GUARD_FAILED;
    auto p = cl->_function;
    auto &ctx = sqjit_context(p->_sharedstate);
    auto *vm = ctx.active_vm;
    SQJitCallWindow window{};
    if(!vm || ctx.active_logs || !SQJitCallWindow::Locate(vm, stack, window) ||
       window.live < p->_nparameters || window.capacity < p->_stacksize + MIN_STACK_OVERHEAD ||
       (vm->_openouters && vm->_openouters->_valptr >= stack))
        return SQ_JIT_NATIVE_GUARD_FAILED;
    auto c = p->_instructions;
    if(c[0].op == _OP_TYPEOF) c += widthGuardSize;
    auto end = sq_member_raw_slot(stack[0], p->_literals[c[3]._arg1]);
    auto pos = sq_member_raw_slot(stack[0], p->_literals[c[4]._arg1]);
    if(!pos || !end ||
       sq_type(*pos) != OT_INTEGER || sq_type(*end) != OT_INTEGER)
        return SQ_JIT_NATIVE_GUARD_FAILED;
    // GETK swaps the previous contents of slot 4 into temp_reg. A fold's
    // first JCMP discards it. A simple advance leaves it there.
    if(!SQJitWriteLog::CanDiscardScratch(ctx, stack + 2, op == CursorOp::Advance ? 2 : int(p->_stacksize)-2))
        return SQ_JIT_NATIVE_GUARD_FAILED;
    const SQInteger count = _integer(stack[1]), start = _integer(*pos), stop = _integer(*end);
    if(count < 0 || start < 0 || start > stop || count > stop - start)
        return SQ_JIT_NATIVE_GUARD_FAILED;
    if(op != CursorOp::Advance) {
        if(!count || count > (SQInteger)sizeof(SQInteger)) return SQ_JIT_NATIVE_GUARD_FAILED;
        constexpr bool little = op == CursorOp::Little;
        auto data = sq_member_raw_slot(stack[0], p->_literals[c[little ? 14 : 16]._arg1]);
        if(!data || sq_type(*data) != OT_STRING || start + count > _string(*data)->_len)
            return SQ_JIT_NATIVE_GUARD_FAILED;
        *out = (SQInteger)fold<little>(_stringval(*data) + start, 0, count, 0);
    } else out->Null();

    // No callbacks or guards after this point. An invalid range must run
    // the original throw or post-incrementing index operation in the VM.
    if(op == CursorOp::Advance) _Swap(ctx.active_vm->temp_reg, stack[4]);
    else ctx.active_vm->temp_reg.Null();
    for(int i = 2; i < p->_stacksize; ++i)
        if(ISREFCOUNTED(sq_type(stack[i]))) stack[i].Null();
    *pos = start + count;
    return SQ_JIT_NATIVE_RETURNED;
}
}

bool sqjit_compile_byte_cursor(SQFunctionProto *p, SQJitNative *native)
{
    if(!p || !native || p->_nparameters != 2 || p->_varparams || p->_bgenerator ||
       p->_ninstructions < 14) return false;
    const auto *c = p->_instructions;
    const int prefix = c[0].op == _OP_TYPEOF ? widthGuardSize : 0;
    const SQInteger length = p->_ninstructions - prefix;
    // Every scratch slot is overwritten on the successful path. Reject
    // larger frames rather than clearing unrelated live values.
    if(!((length == 14 && p->_stacksize == 5) ||
         (length == 24 && p->_stacksize == 7) ||
         (length == 25 && p->_stacksize == 6))) return false;
    auto literal = [p](SQInteger k) {
        return k >= 0 && k < p->_nliterals && sq_type(p->_literals[k]) == OT_STRING;
    };
    if(prefix) {
        // The entry already requires an integer count. Match exactly
        // if (typeof count != "integer") throw literal, including the
        // interned type name used by SQVM::TypeOf. Other types run in the VM.
        if(c[0]._arg0 != 2 || c[0]._arg1 != 1 ||
           c[1].op != _OP_NE || c[1]._arg0 != 2 || c[1]._arg2 != 2 || !c[1]._arg3 ||
           !literal(c[1]._arg1) || _string(p->_literals[c[1]._arg1]) != _string((*p->_sharedstate->_types)[0]) ||
           c[2].op != _OP_JZ || c[2]._arg0 != 2 || c[2]._arg1 != 2 ||
           c[3].op != _OP_LOAD || c[3]._arg0 != 2 || !literal(c[3]._arg1) ||
           c[4].op != _OP_THROW || c[4]._arg0 != 2) return false;
        c += prefix;
    }
    if(c[0].op != _OP_LOADINT || c[0]._arg0 != 2 || c[0]._arg1 != 0 ||
       c[1].op != _OP_CMP || c[1]._arg0 != 2 || c[1]._arg1 != 2 || c[1]._arg2 != 1 || c[1]._arg3 != CMP_L ||
       c[2].op != _OP_OR || c[2]._arg0 != 2 || c[2]._arg1 != 5 || c[2]._arg2 != 2 ||
       c[3].op != _OP_GETK || c[3]._arg0 != 3 || !literal(c[3]._arg1) || c[3]._arg2 != 0 ||
       c[4].op != _OP_GETK || c[4]._arg0 != 4 || !literal(c[4]._arg1) || c[4]._arg2 != 0 ||
       c[5].op != _OP_SUB || c[5]._arg0 != 3 || c[5]._arg1 != 4 || c[5]._arg2 != 3 ||
       c[6].op != _OP_CMP || c[6]._arg0 != 3 || c[6]._arg1 != 3 || c[6]._arg2 != 1 || c[6]._arg3 != CMP_G ||
       c[7].op != _OP_MOVE || c[7]._arg0 != 2 || c[7]._arg1 != 3 ||
       c[8].op != _OP_JZ || c[8]._arg0 != 2 || c[8]._arg1 != 2 ||
       c[9].op != _OP_LOAD || c[9]._arg0 != 2 || !literal(c[9]._arg1) ||
       c[10].op != _OP_THROW || c[10]._arg0 != 2) return false;
    if(length == 14) {
        if(c[11].op != _OP_LOAD || c[11]._arg0 != 2 || c[11]._arg1 != c[4]._arg1 ||
           c[12].op != _OP_COMPARITH || c[12]._arg0 != 2 || c[12]._arg1 != 1 ||
           c[12]._arg2 != 2 || c[12]._arg3 != '+' ||
           c[13].op != _OP_RETURN || c[13]._arg0 != 0xff) return false;
        native->_code.SetStub((void *)checked_cursor<CursorOp::Advance>);
    } else {
        const bool little = length == 25;
        const SQInteger exit = length-1;
        const SQJitProto::LoopRegion r{prefix+13, prefix+13, prefix+exit-1, prefix+exit};
        if(c[11].op != _OP_LOADINT || c[11]._arg0 != 2 || c[11]._arg1 != 0 ||
           c[12].op != _OP_LOADINT || c[12]._arg0 != 3 || c[12]._arg1 != 0 ||
           !matches_fold(p, r) || c[13]._arg0 != 1 || c[13]._arg2 != 3 ||
           c[little ? 14 : 16]._arg2 != 0 || c[little ? 15 : 17]._arg1 != c[4]._arg1 ||
           c[little ? 21 : 20]._arg0 != 2 || c[exit].op != _OP_RETURN ||
           c[exit]._arg0 != 1 || c[exit]._arg1 != 2) return false;
        native->_code.SetStub(little ? (void *)checked_cursor<CursorOp::Little> :
                                      (void *)checked_cursor<CursorOp::Big>);
    }
    native->_native_kind = SQ_JIT_NATIVE_BYTE_CURSOR;
    // A direct call still needs initialized scratch storage to check the
    // old owners. It never publishes a new reference into the caller.
    native->_stack_storage_slots = p->_stacksize;
    native->_stack_live_slots = 0;
    return true;
}

namespace {
// while (i < limit && bytes[i] != literal) ++i
// Entry is the JZ after the short-circuit test. Its first byte has
// already been observed. Resume at the next byte, even on a hot backedge.
SQInteger search_bytes(SQObjectPtr *stack, SQInteger *ip, SQClosure *closure)
{
    auto p = closure->_function;
    auto c = p->_instructions + *ip - 6;
    auto &ctx = sqjit_context(p->_sharedstate);
    auto &condition = stack[c[0]._arg0];
    if(!ctx.active_vm || ctx.active_logs || sq_type(condition) != OT_BOOL)
        return SQ_JIT_NATIVE_GUARD_FAILED;
    if(_integer(condition)) {
        auto &index = stack[c[0]._arg2];
        const auto &bound = stack[c[0]._arg1];
        const auto &bytes = stack[c[2]._arg1];
        auto &different = stack[c[2]._arg0];
        if(sq_type(index) != OT_INTEGER || sq_type(bound) != OT_INTEGER ||
           sq_type(bytes) != OT_STRING || sq_type(different) != OT_BOOL ||
           sq_type(stack[c[3]._arg0]) != OT_INTEGER ||
           ISREFCOUNTED(sq_type(ctx.active_vm->temp_reg)))
            return SQ_JIT_NATIVE_GUARD_FAILED;
        const SQInteger i = _integer(index), limit = _integer(bound);
        if(i < 0 || i >= limit || limit > _string(bytes)->_len)
            return SQ_JIT_NATIVE_GUARD_FAILED;
        const auto data = _stringval(bytes);
        const auto match = static_cast<const SQChar *>(
            std::memchr(data + i + 1, c[3]._arg1, size_t(limit - i - 1)));
        index = match ? SQInteger(match - data) : limit;
        // At the bound, AND skips the final indexed read and comparison.
        // The previous NE is still true. A match leaves it false.
        different = !match;
        condition = false;
    }
    *ip += 3;
    return SQ_JIT_NATIVE_RETURNED;
}
}

static bool matches_search(SQFunctionProto *p, const SQJitProto::LoopRegion &r)
{
    if(sizeof(SQChar) != 1 || r.start < 0 || r.header != r.start + 6 ||
       r.end != r.header + 2 || r.exit != r.end + 1 || r.exit >= p->_ninstructions)
        return false;
    const auto c = p->_instructions + r.start;
    const int test = c[0]._arg0, i = c[0]._arg2, limit = c[0]._arg1, bytes = c[2]._arg1;
    // Post-increment also writes the old index to a scratch slot. It
    // must be the same slot that the next CMP immediately overwrites.
    const bool increment = c[7].op == _OP_INCL || (c[7].op == _OP_PINCL && c[7]._arg0 == test);
    if(i >= test || limit < 0 || limit >= test || bytes < 0 || bytes >= test ||
       i == limit || test + 2 >= p->_stacksize ||
       c[0].op != _OP_CMP || c[0]._arg3 != CMP_L ||
       c[1].op != _OP_AND || c[1]._arg0 != test || c[1]._arg2 != test || c[1]._arg1 != 4 ||
       c[2].op != _OP_GET || c[2]._arg0 != test + 1 || c[2]._arg2 != i ||
       c[3].op != _OP_LOADINT || c[3]._arg0 != test + 2 || c[3]._arg1 < 0 || c[3]._arg1 > 255 ||
       c[4].op != _OP_NE || c[4]._arg0 != test + 1 || c[4]._arg1 != test + 2 ||
       c[4]._arg2 != test + 1 || c[4]._arg3 != 0 ||
       c[5].op != _OP_MOVE || c[5]._arg0 != test || c[5]._arg1 != test + 1 ||
       c[6].op != _OP_JZ || c[6]._arg0 != test || c[6]._arg1 != 2 ||
       !increment || c[7]._arg1 != i || c[7]._arg3 != 1 ||
       c[8].op != _OP_JMP || c[8]._arg1 != -9)
        return false;
    return true;
}

bool sqjit_compile_byte_search(SQFunctionProto *p, const SQJitProto::LoopRegion &r, SQJitCode &out)
{
    if(!matches_search(p, r)) return false;
    out.SetStub((void *)search_bytes);
    return true;
}

namespace {
// Append or prepend (value & 255).tochar(), shifting value logically by
// eight each time. The VM may already have run a prefix before OSR.
SQInteger pack_bytes(SQObjectPtr *stack, SQInteger *ip, SQClosure *closure)
{
    auto p = closure->_function;
    const auto *c = p->_instructions + *ip;
    auto &ctx = sqjit_context(p->_sharedstate);
    auto vm = ctx.active_vm;
    auto &index = stack[c[0]._arg2], &bound = stack[c[0]._arg0];
    auto &value = stack[c[2]._arg2], &output = stack[c[5]._arg0];
    const int t = c[1]._arg0;
    const bool append = c[5]._arg1 == t;
    if(!vm || ctx.active_logs || sq_type(index) != OT_INTEGER || sq_type(bound) != OT_INTEGER ||
       sq_type(value) != OT_INTEGER || sq_type(output) != OT_STRING)
        return SQ_JIT_NATIVE_GUARD_FAILED;
    const SQInteger first = _integer(index), limit = _integer(bound);
    const SQString *prefix = _string(output);
    if(first < 0 || first >= limit || limit > (SQInteger)sizeof(SQInteger) ||
       prefix->_len > (SQInteger)sizeof(SQInteger) - (limit - first))
        return SQ_JIT_NATIVE_GUARD_FAILED;

    // The native call pushes its result above the receiver and clears that
    // slot and the following one on return. Never skip a release hook, a
    // closed outer, stack growth, or a replacement/bound number delegate.
    if(vm->_nnativecalls >= MAX_NATIVE_CALLS || vm->_top != vm->_stackbase + t + 2 ||
       vm->_top + MIN_STACK_OVERHEAD > (SQInteger)vm->_stack.size() ||
       (vm->_openouters && vm->_openouters->_valptr >= stack + t + 1) ||
       ISREFCOUNTED(sq_type(stack[t])) || ISREFCOUNTED(sq_type(stack[t+1])) ||
       ISREFCOUNTED(sq_type(stack[t+2])) || sq_type(stack[t+3]) != OT_NULL ||
       !SQJitWriteLog::CanReleaseInContext(ctx, vm->temp_reg) ||
       sqjit_number_delegate_guard(closure, &p->_literals[c[3]._arg1],
           sq_native_number_tochar()) != SQ_JIT_NATIVE_RETURNED)
        return SQ_JIT_NATIVE_GUARD_FAILED;

    const SQInteger count = limit - first, size = prefix->_len + count;
    SQUnsignedInteger bits = (SQUnsignedInteger)_integer(value);
    SQChar bytes[sizeof(SQInteger)];
    std::memcpy(bytes + (append ? 0 : count), prefix->_val, prefix->_len);
    SQInteger last = 0;
    for(SQInteger i = 0; i < count; ++i) {
        last = bits & 255;
        bytes[append ? prefix->_len + i : count - 1 - i] = (SQChar)last;
        bits >>= 8;
    }

    // PREPCALLK swaps the masked byte into temp_reg. A one-character
    // concatenation with an empty string can reuse tochar's interned result.
    vm->temp_reg = last;
    // The caller may still have a scalar in the native return slot.
    stack[t+2].Null();
    if(size == 1) {
        SQObjectPtr ch(SQString::Create(p->_sharedstate, bytes, 1));
        if(!append || !vm->StringAppendInPlace(output, ch)) output = ch;
    } else {
        auto result = SQString::CreateUninterned(p->_sharedstate, size);
        std::memcpy(result->_val, bytes, size);
        output = result;
    }
    value = (SQInteger)bits;
    index = limit;
    stack[t] = limit - 1;
    stack[t+1] = last;
    *ip += 1 + c[0]._arg1;
    return SQ_JIT_NATIVE_RETURNED;
}
}

bool sqjit_compile_byte_pack(SQFunctionProto *p, const SQJitProto::LoopRegion &r, SQJitCode &out)
{
    if(sizeof(SQChar) != 1 || r.start < 0 || r.start != r.header || r.end != r.header + 9 ||
       r.exit != r.end + 1 || r.exit >= p->_ninstructions) return false;
    const auto *c = p->_instructions + r.header;
    const int t = c[1]._arg0, i = c[0]._arg2, limit = c[0]._arg0;
    const int value = c[2]._arg2, dest = c[5]._arg0;
    // Only the two final scratch registers can be overwritten. All four
    // inputs must be distinct and survive each iteration independently.
    if(t + 2 != p->_stacksize || i >= t || limit >= t || value >= t || dest >= t ||
       i == limit || i == value || i == dest || limit == value || limit == dest || value == dest)
        return false;
    if(c[0].op != _OP_JCMP || c[0]._arg3 != CMP_L || c[0]._arg1 != 9 ||
       c[1].op != _OP_LOADINT || c[1]._arg0 != t || c[1]._arg1 != 255 ||
       c[2].op != _OP_BITW || c[2]._arg0 != t || c[2]._arg1 != t || c[2]._arg3 != BW_AND ||
       c[3].op != _OP_PREPCALLK || c[3]._arg0 != t || c[3]._arg2 != t || c[3]._arg3 != t+1 ||
       c[3]._arg1 < 0 || c[3]._arg1 >= p->_nliterals || sq_type(p->_literals[c[3]._arg1]) != OT_STRING ||
       c[4].op != _OP_CALL || c[4]._arg0 != t || c[4]._arg1 != t || c[4]._arg2 != t+1 || c[4]._arg3 != 1 ||
       c[5].op != _OP_ADD || !((c[5]._arg2 == dest && c[5]._arg1 == t) ||
                              (c[5]._arg2 == t && c[5]._arg1 == dest)) ||
       c[6].op != _OP_LOADINT || c[6]._arg0 != t || c[6]._arg1 != 8 ||
       c[7].op != _OP_BITW || c[7]._arg0 != value || c[7]._arg1 != t ||
       c[7]._arg2 != value || c[7]._arg3 != BW_USHIFTR ||
       c[8].op != _OP_PINCL || c[8]._arg0 != t || c[8]._arg1 != i || c[8]._arg3 != 1 ||
       c[9].op != _OP_JMP || c[9]._arg1 != -10) return false;
    out.SetStub((void *)pack_bytes);
    return true;
}

namespace {
// Compile against the actual delegate, then check it again at every entry.
// A replacement, weak reference or bound clone must go through the VM.
SQBuiltin string_method(SQFunctionProto *p, SQInteger k)
{
    auto &methods = p->_sharedstate->_string_default_delegate;
    if(sq_type(methods) != OT_TABLE) return SQBuiltin::Generic;
    auto *slot = _table(methods)->GetRawSlot(p->_literals[k]);
    return slot && sq_type(*slot) == OT_NATIVECLOSURE ?
        _nativeclosure(*slot)->_builtin : SQBuiltin::Generic;
}

bool string_window(SQJitContext &ctx, SQObjectPtr *stack, SQFunctionProto *p, SQJitCallWindow &window)
{
    auto vm = ctx.active_vm;
    return vm && !ctx.active_logs && SQJitCallWindow::Locate(vm, stack, window) &&
        window.live >= p->_nparameters && window.capacity >= p->_stacksize + MIN_STACK_OVERHEAD &&
        (!vm->_openouters || vm->_openouters->_valptr < stack);
}

// Scan to a literal delimiter, throw if missing, slice [cursor, match)
// and advance past it. Do not consume any bytes on a side exit.
SQInteger terminated_cursor(SQObjectPtr *stack, SQObjectPtr *out, SQClosure *cl)
{
    if(!stack || !out || !cl || cl->_env || sq_type(stack[0]) != OT_INSTANCE)
        return SQ_JIT_NATIVE_GUARD_FAILED;
    auto p = cl->_function;
    auto &ctx = sqjit_context(p->_sharedstate);
    auto c = p->_instructions;
    SQJitCallWindow window{};
    if(!string_window(ctx, stack, p, window) || string_method(p, c[15]._arg1) != SQBuiltin::Slice ||
       (window.live <= p->_stacksize && sq_type(stack[p->_stacksize]) != OT_NULL))
        return SQ_JIT_NATIVE_GUARD_FAILED;
    const auto &key = p->_literals[c[1]._arg1];
    auto data = sq_member_raw_slot(stack[0], p->_literals[c[0]._arg1]);
    auto cursor = sq_member_raw_slot(stack[0], key);
    auto bound = sq_member_raw_slot(stack[0], p->_literals[c[2]._arg1]);
    if(!data || sq_type(*data) != OT_STRING || !cursor || sq_type(*cursor) != OT_INTEGER ||
       !bound || sq_type(*bound) != OT_INTEGER) return SQ_JIT_NATIVE_GUARD_FAILED;
    const SQInteger start = _integer(*cursor), limit = _integer(*bound);
    if(start < 0 || start >= limit || limit > _string(*data)->_len ||
       !SQJitWriteLog::CanDiscardScratch(ctx, stack + 1, 7))
        return SQ_JIT_NATIVE_GUARD_FAILED;

    const auto bytes = _stringval(*data);
    const auto match = static_cast<const SQChar *>(
        std::memchr(bytes + start, c[6]._arg1, size_t(limit - start)));
    if(!match) return SQ_JIT_NATIVE_GUARD_FAILED;
    const SQInteger end = match - bytes;
    SQObjectPtr value(_string(*data)->Slice(start, end - start));

    // GETK before slice swaps the previous delimiter into temp_reg.
    // A direct call must leave no references beyond the caller's top.
    ctx.active_vm->temp_reg = SQInteger(c[6]._arg1);
    if(window.live > 1) stack[1] = *data; else stack[1].Null();
    if(window.live > 2) stack[2] = end; else stack[2].Null();
    if(window.live > 3) stack[3] = limit; else stack[3].Null();
    if(window.live > 4) stack[4] = value; else stack[4].Null();
    if(window.live > 5) stack[5] = key; else stack[5].Null();
    if(window.live > 6) stack[6] = end + 1; else stack[6].Null();
    if(window.live > 7) stack[7] = end; else stack[7].Null();
    *cursor = end + 1;
    *out = value;
    return SQ_JIT_NATIVE_RETURNED;
}

bool is_strip(SQBuiltin op)
{
    return op == SQBuiltin::Strip || op == SQBuiltin::LeftStrip || op == SQBuiltin::RightStrip;
}

SQInteger strip_wrapper(SQObjectPtr *stack, SQObjectPtr *out, SQClosure *cl)
{
    if(!stack || !out || !cl || cl->_env || sq_type(stack[1]) != OT_STRING)
        return SQ_JIT_NATIVE_GUARD_FAILED;
    auto p = cl->_function;
    auto c = p->_instructions;
    auto &ctx = sqjit_context(p->_sharedstate);
    SQJitCallWindow window{};
    const auto op = string_method(p, c[0]._arg1);
    // CallNative pushes a result and clears it and the following slot.
    // These can still contain values from the caller. Count their owners
    // together with the receiver and character set before dropping any.
    const SQInteger top = p->_stacksize;
    if(!is_strip(op) || !string_window(ctx, stack, p, window) ||
       ctx.active_vm->_nnativecalls >= MAX_NATIVE_CALLS ||
       !SQJitWriteLog::CanDiscardScratch(ctx, stack+3, top+2-3))
        return SQ_JIT_NATIVE_GUARD_FAILED;

    auto input = _string(stack[1]);
    auto chars = p->_stacksize == 5 ? _string(p->_literals[c[1]._arg1]) : nullptr;
    SQObjectPtr value(input->Strip(chars, op != SQBuiltin::RightStrip, op != SQBuiltin::LeftStrip));
    _Swap(ctx.active_vm->temp_reg, stack[2]);
    stack[top].Null();
    stack[top+1].Null();
    if(window.live > 2) stack[2] = value; else stack[2].Null();
    if(window.live > 3) stack[3] = input; else stack[3].Null();
    if(chars) {
        if(window.live > 4) stack[4] = chars; else stack[4].Null();
    }
    *out = value;
    return SQ_JIT_NATIVE_RETURNED;
}

bool string_literal(SQFunctionProto *p, SQInteger k)
{
    return k >= 0 && k < p->_nliterals && sq_type(p->_literals[k]) == OT_STRING;
}
}

bool sqjit_compile_string_method(SQFunctionProto *p, SQJitNative *native)
{
    if(!p || !native || !p->_sharedstate || p->_bgenerator || p->_varparams ||
       p->_ndefaultparams || p->_noutervalues) return false;
    const auto *c = p->_instructions;
    if(p->_nparameters == 1 && p->_stacksize == 8 && p->_ninstructions == 24) {
        for(int i = 0; i < 3; ++i)
            if(c[i].op != _OP_GETK || c[i]._arg0 != i+1 || c[i]._arg2 != 0 ||
               !string_literal(p, c[i]._arg1)) return false;
        if(!matches_search(p, {9, 3, 11, 12}) || c[3]._arg0 != 4 || c[3]._arg1 != 3 ||
           c[3]._arg2 != 2 || c[5]._arg1 != 1 ||
           c[12].op != _OP_JCMP || c[12]._arg0 != 3 || c[12]._arg1 != 2 ||
           c[12]._arg2 != 2 || c[12]._arg3 != CMP_GE ||
           c[13].op != _OP_LOAD || c[13]._arg0 != 4 || !string_literal(p, c[13]._arg1) ||
           c[14].op != _OP_THROW || c[14]._arg0 != 4 ||
           c[15].op != _OP_PREPCALLK || c[15]._arg0 != 4 || c[15]._arg2 != 1 ||
           c[15]._arg3 != 5 || !string_literal(p, c[15]._arg1) ||
           string_method(p, c[15]._arg1) != SQBuiltin::Slice ||
           c[16].op != _OP_GETK || c[16]._arg0 != 6 || c[16]._arg1 != c[1]._arg1 || c[16]._arg2 != 0 ||
           c[17].op != _OP_MOVE || c[17]._arg0 != 7 || c[17]._arg1 != 2 ||
           c[18].op != _OP_CALL || c[18]._arg0 != 4 || c[18]._arg1 != 4 ||
           c[18]._arg2 != 5 || c[18]._arg3 != 3 ||
           c[19].op != _OP_LOAD || c[19]._arg0 != 5 || c[19]._arg1 != c[1]._arg1 ||
           c[20].op != _OP_LOADINT || c[20]._arg0 != 6 || c[20]._arg1 != 1 ||
           c[21].op != _OP_ADD || c[21]._arg0 != 6 || c[21]._arg1 != 6 || c[21]._arg2 != 2 ||
           c[22].op != _OP_SET || c[22]._arg0 != 0xff || c[22]._arg1 != 0 ||
           c[22]._arg2 != 5 || c[22]._arg3 != 6 ||
           c[23].op != _OP_RETURN || c[23]._arg0 != 1 || c[23]._arg1 != 4) return false;
        native->_native_kind = SQ_JIT_NATIVE_BYTE_CURSOR;
        native->_code.SetStub((void *)terminated_cursor);
        native->_stack_storage_slots = p->_stacksize;
        native->_stack_live_slots = 1;
        return true;
    }
    // Strip wrappers with a default or literal character set.
    if(p->_nparameters != 2 || (p->_stacksize != 4 && p->_stacksize != 5) ||
       p->_ninstructions != p->_stacksize-1) return false;
    const auto &call = c[p->_ninstructions-2], &ret = c[p->_ninstructions-1];
    if(c[0].op != _OP_PREPCALLK || c[0]._arg0 != 2 || c[0]._arg2 != 1 || c[0]._arg3 != 3 ||
       !string_literal(p, c[0]._arg1) || !is_strip(string_method(p, c[0]._arg1)) ||
       (p->_stacksize == 5 && (c[1].op != _OP_LOAD || c[1]._arg0 != 4 || !string_literal(p, c[1]._arg1))) ||
       (call.op != _OP_CALL && call.op != _OP_TAILCALL) || call._arg0 != 2 || call._arg1 != 2 ||
       call._arg2 != 3 || call._arg3 != p->_stacksize-3 ||
       ret.op != _OP_RETURN || ret._arg0 != 1 || ret._arg1 != 2) return false;
    native->_native_kind = SQ_JIT_NATIVE_STRING_STRIP;
    native->_stack_storage_slots = p->_stacksize;
    native->_stack_live_slots = 2;
    native->_code.SetStub((void *)strip_wrapper);
    return true;
}
