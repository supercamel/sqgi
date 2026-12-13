#include "sqpcheader.h"
#include "jit/sqjit_backend_x64_emit.h"
#include <stdio.h>
#include <string.h>
#include <limits.h>
#include <limits>

#define CHECK(cond, msg) do { if(!(cond)) { fprintf(stderr, "FAIL: %s\n", msg); ++rc; } } while(0)

int main()
{
    int rc = 0;
    SQJitNativeCodeBuffer buf = {};
    CHECK(!sqjit_native_emit_alloc_frame(&buf, -1), "negative frame size rejected");
    for(SQInteger bytes : {4056, 4096, 4104, 8192, 8200}) {
        buf = {};
        CHECK(sqjit_native_emit_alloc_frame(&buf, bytes), "allocate a native frame near a page boundary");
        SQInteger remaining = bytes, pos = 0;
        while(remaining > 0 && pos + 7 <= buf.size) {
            SQInt32 step;
            memcpy(&step, buf.Bytes() + pos + 3, sizeof(step));
            CHECK(!memcmp(buf.Bytes() + pos, "\x48\x81\xec", 3) && step > 0 && step <= remaining,
                "frame allocation descends by the encoded amount");
            if(step <= 0 || step > remaining) break;
            pos += 7;
#if SQJIT_ABI_WIN64
            CHECK(step <= 4096 && pos + 4 <= buf.size && !memcmp(buf.Bytes() + pos, "\x48\x85\x04\x24", 4),
                "Win64 touches each new stack page and the exact final RSP before helper calls");
            pos += 4;
#endif
            remaining -= step;
        }
        CHECK(!remaining && pos == buf.size, "probe sequence matches the entire frame");
    }
    buf = {};
    CHECK(sqjit_native_emit_local_increment(&buf, SQInstruction(_OP_INCL, 255, 1, 0, -1), 0, false, 0) &&
        sqjit_native_emit_local_increment(&buf, SQInstruction(_OP_INCL, 255, 15, 0, -128), 0, false, 0) &&
        sqjit_native_emit_local_increment(&buf, SQInstruction(_OP_INCL, 255, 16, 0, 127), 0, false, 0),
        "signed-byte increments emit for pinned and frame slots");
    const unsigned char increments[] = {0x49,0x83,0xc6,0xff, 0x48,0x83,0x45,0x80,0x80,
        0x48,0x83,0x85,0x78,0xff,0xff,0xff,0x7f};
    CHECK(buf.size == sizeof(increments) && !memcmp(buf.Bytes(), increments, sizeof(increments)),
        "increment encoding selects the right displacement at the signed-byte boundary");
    buf = {};
    for(auto &slot : buf.pinned_slots) slot = -1;
    buf.local_base = 15;
    CHECK(sqjit_native_emit_mov_rax_mem(&buf, 0) &&
        sqjit_native_emit_local_increment(&buf, SQInstruction(_OP_INCL, 255, 1, 0, -1), 0, false, 0),
        "an inlined frame addresses its receiver and first parameter");
    const unsigned char nested[] = {0x48,0x8b,0x85,0x80,0xff,0xff,0xff,
        0x48,0x83,0x85,0x78,0xff,0xff,0xff,0xff};
    CHECK(buf.size == sizeof(nested) && !memcmp(buf.Bytes(), nested, sizeof(nested)),
        "inlined increment uses the physical slot when choosing the displacement width");
    buf = {};
    buf.cache_floats = true;
    CHECK(sqjit_native_emit_mov_local_float_xmm0(&buf, 2) && sqjit_native_emit_copy_float(&buf, 6, 2),
        "caller value and copied argument share a register");
    buf.local_base = 5;
    SQInteger before_spill = buf.size;
    CHECK(sqjit_native_emit_mov_xmm0_local_float(&buf, 1) && buf.size == before_spill+3,
        "inlined argument reads the caller register under its new local number");
    CHECK(sqjit_native_emit_mov_local_float_xmm0(&buf, 2),
        "callee local with the same index as a caller local is independent");
    sqjit_native_discard_float_slot(&buf, 1);
    before_spill = buf.size;
    CHECK(sqjit_native_flush_float_cache(&buf) && buf.size == before_spill+16,
        "a helper spills the two remaining owners");
    SQInt32 caller_disp=0, nested_disp=0;
    memcpy(&caller_disp,buf.Bytes()+before_spill+4,4);
    memcpy(&nested_disp,buf.Bytes()+before_spill+12,4);
    CHECK(caller_disp == -24 && nested_disp == -64,
        "caller and nested spill addresses each count their window base once");
    buf = {};
    CHECK(sqjit_native_emit_mov_rax_imm64(&buf, 0x12345678), "immediate emits");
    CHECK(sqjit_native_emit_ret(&buf), "return emits");
    const unsigned char immediate[] = {0x48, 0xb8, 0x78, 0x56, 0x34, 0x12, 0, 0, 0, 0, 0xc3};
    CHECK(buf.size == sizeof(immediate) && !memcmp(buf.Bytes(), immediate, sizeof(immediate)),
        "64-bit immediate encoding");

    buf = {};
    SQInteger shift = 64;
    CHECK(sqjit_native_emit_bitwise_rax(&buf, BW_SHIFTL, 0, &shift) && buf.size == 0,
        "a constant shift by the word width needs no instruction");
    CHECK(!sqjit_native_emit_bitwise_rax(&buf, 0xff, 0, nullptr) && buf.size == 0,
        "unknown bitwise operation is rejected before emitting code");
#ifdef _SQ64
    SQInteger mask = UINT32_MAX;
    CHECK(sqjit_native_emit_bitwise_rax(&buf, BW_AND, 0, &mask), "unsigned low-word mask emits");
    const unsigned char zero_extend[] = {0x89, 0xc0};
    CHECK(buf.size == sizeof(zero_extend) && !memcmp(buf.Bytes(), zero_extend, sizeof(zero_extend)),
        "low-word mask uses a zero-extending register move");
#endif

    buf = {};
    SQInteger patch = -1;
    CHECK(sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_NE, &patch), "branch emits");
    CHECK(sqjit_native_patch_i32(&buf, patch, -6), "backwards relative branch patches");
    const unsigned char branch[] = {0x0f, 0x85, 0xfa, 0xff, 0xff, 0xff};
    CHECK(buf.size == sizeof(branch) && !memcmp(buf.Bytes(), branch, sizeof(branch)),
        "backwards branch encoding");
    CHECK(!sqjit_native_patch_i32(&buf, -1, 0), "negative patch offset rejected");
    CHECK(!sqjit_native_patch_i32(&buf, (std::numeric_limits<SQInteger>::max)(), 0),
        "largest patch offset rejected");
    CHECK(!sqjit_native_patch_i32(&buf, buf.size - 3, 0), "partial patch rejected");
#ifdef _SQ64
    CHECK(!sqjit_native_patch_i32(&buf, patch, (SQInteger)INT_MAX + 1), "overflowing displacement rejected");
#endif
    CHECK(!memcmp(buf.Bytes(), branch, sizeof(branch)), "rejected patches preserve bytes");
    SQJitNativeReloc relocs[1] = {};
    SQInteger count = 0;
    CHECK(sqjit_native_record_reloc(relocs, &count, 1, patch, 17), "relocation records target");
    CHECK(!sqjit_native_record_reloc(relocs, &count, 1, 0, 0), "relocation capacity enforced");
    CHECK(count == 1 && relocs[0].patch_offset == patch && relocs[0].target_ip == 17,
        "overflow preserves relocation");

    buf = {};
    CHECK(sqjit_native_emit_mov_local_mem_rax(&buf, 1), "pinned slot can spill to memory");
    const unsigned char spill[] = {0x48, 0x89, 0x85, (unsigned char)(-2 * (SQInteger)sizeof(SQInteger)), 0xff, 0xff, 0xff};
    CHECK(buf.size == sizeof(spill) && !memcmp(buf.Bytes(), spill, sizeof(spill)), "slot 1 spill encoding");
    CHECK(sqjit_native_pinned_slot_reg(1) == 14 && sqjit_native_pinned_slot_reg(2) == 15 &&
        sqjit_native_pinned_slot_reg(3) == 3, "callee-saved pinned registers");
    buf = {};
    buf.pinned_slots[0] = 9;
    CHECK(sqjit_native_pinned_slot_reg(&buf, 9) == 14 && sqjit_native_pinned_slot_reg(&buf, 1) == -1,
        "register assignment is local to the compilation buffer");
    CHECK(sqjit_native_emit_mov_mem_rax(&buf, 9), "selected slot writes its assigned register");
    const unsigned char selected[] = {0x49, 0x89, 0xc6};
    CHECK(buf.size == sizeof(selected) && !memcmp(buf.Bytes(), selected, sizeof(selected)), "selected r14 move encoding");

    buf = {};
    CHECK(sqjit_native_emit_mov_r13_rdi(&buf) && sqjit_native_emit_mov_r12_rsi(&buf) &&
        sqjit_native_emit_mov_rax_arg3(&buf), "incoming ABI arguments emit");
#if SQJIT_ABI_WIN64
    const unsigned char args[] = {0x49,0x89,0xcd, 0x49,0x89,0xd4, 0x4c,0x89,0xc0};
#else
    const unsigned char args[] = {0x49,0x89,0xfd, 0x49,0x89,0xf4, 0x48,0x89,0xd0};
#endif
    CHECK(buf.size == sizeof(args) && !memcmp(buf.Bytes(), args, sizeof(args)), "incoming ABI encoding");
    buf = {};
    CHECK(sqjit_native_emit_push_abi_preserved_arg_regs(&buf) &&
        sqjit_native_emit_pop_abi_preserved_arg_regs(&buf), "ABI save and restore emit");
#if SQJIT_ABI_WIN64
    const unsigned char saved[] = {0x57, 0x56, 0x5e, 0x5f};
    CHECK(buf.size == sizeof(saved) && !memcmp(buf.Bytes(), saved, sizeof(saved)), "Win64 nonvolatile argument registers");
#else
    CHECK(buf.size == 0, "SysV argument registers are volatile");
#endif
    buf = {};
    CHECK(sqjit_native_emit_call_rax(&buf), "helper call emits");
#if SQJIT_ABI_WIN64
    const unsigned char call[] = {0x49,0x89,0xc3, 0x48,0x83,0xec,0x30, 0x4c,0x89,0x44,0x24,0x20,
        0x49,0x89,0xc9, 0x49,0x89,0xd0, 0x48,0x89,0xf2, 0x48,0x89,0xf9, 0x41,0xff,0xd3, 0x48,0x83,0xc4,0x30};
    CHECK(buf.size == sizeof(call) && !memcmp(buf.Bytes(), call, sizeof(call)),
        "Win64 helper arguments, shadow space and 16-byte alignment");
#else
    CHECK(buf.size == 2 && buf.Bytes()[0] == 0xff && buf.Bytes()[1] == 0xd0, "SysV helper call encoding");
#endif
    buf = {};
    CHECK(sqjit_native_emit_convert_rax_float(&buf), "integer-to-float conversion emits");
    const unsigned char convert[] = {
        0x66, 0x0f, 0x57, 0xc0,
        sizeof(SQFloat) == 4 ? (unsigned char)0xf3 : (unsigned char)0xf2,
#ifdef _SQ64
        0x48,
#endif
        0x0f, 0x2a, 0xc0};
    CHECK(buf.size == sizeof(convert) && !memcmp(buf.Bytes(), convert, sizeof(convert)),
        "native signed integer conversion encoding");

    buf = {};
    buf.cache_floats = buf.pool_floats = true;
    CHECK(buf.FinishFloatPool() && buf.size == 0, "no pool for a region without floating literals");
    const SQUnsignedInteger payloads[] = {0x8000000000000000ULL, 0x7ff80000000000a1ULL,
        0x7ff80000000000a2ULL, 0x7ff80000000000a1ULL};
    for(auto bits : payloads) {
        SQFloat value;
        memcpy(&value, &bits, sizeof(value));
        CHECK(sqjit_native_emit_mov_local_float_const(&buf, 2, value), "emit RIP-relative literal");
    }
    CHECK(sqjit_native_emit_mov_local_float_const(&buf, 2, 0.0) &&
        buf.size == 36 && buf.float_uses.size() == 4, "only positive zero may use XOR");
    CHECK(sqjit_native_emit_u8(&buf, 0xc3) && buf.FinishFloatPool() &&
        buf.size == 64 && buf.float_uses.empty(), "pool is aligned, deduplicated and after RET");
    for(int i=0; i<4; ++i) {
        SQInt32 offset;
        memcpy(&offset, buf.Bytes() + i*8 + 4, sizeof(offset));
        SQInteger address = (i+1)*8 + offset;
        CHECK(address >= 40 && address <= 56 && !(address % 8) &&
            !memcmp(buf.Bytes() + address, &payloads[i], sizeof(SQFloat)),
            "RIP-relative load preserves signed zero and NaN payload bits");
    }
    buf = {};
    buf.cache_floats = buf.pool_floats = true;
    CHECK(sqjit_native_emit_mov_local_float_const(&buf, 2, 2.5) &&
        buf.Reserve(SQJitNativeCodeBuffer::MAX_CAPACITY - buf.size), "stage a full region");
    buf.size = SQJitNativeCodeBuffer::MAX_CAPACITY;
    CHECK(!buf.FinishFloatPool(), "a pool that does not fit rejects the region");

    for(auto kind : {SQ_NATIVE_MATH_SQRT, SQ_NATIVE_MATH_FABS, SQ_NATIVE_MATH_FLOOR,
                     SQ_NATIVE_MATH_CEIL, SQ_NATIVE_MATH_SIN}) {
        const SQNativeMathSpec spec = {kind, nullptr, 1, nullptr, nullptr};
        buf = {};
        // A null evaluator can only succeed for an inline operation.
        const bool emitted = sqjit_native_emit_scalar_math(buf, spec);
        CHECK(emitted == sqjit_native_math_is_inline(kind), "inline math agrees with the spill policy");
        if(kind == SQ_NATIVE_MATH_SQRT) {
            const unsigned char root[] = {0xf2,0x0f,0x51,0xc0};
            CHECK(buf.size == sizeof(root) && !memcmp(buf.Bytes(),root,sizeof(root)), "scalar square root");
        } else if(kind == SQ_NATIVE_MATH_FABS) {
            const unsigned char abs[] = {0x66,0x0f,0x73,0xf0,1,0x66,0x0f,0x73,0xd0,1};
            CHECK(buf.size == sizeof(abs) && !memcmp(buf.Bytes(),abs,sizeof(abs)), "clear only the sign bit");
        } else if(emitted) {
            const unsigned char round[] = {0x66,0x0f,0x3a,0x0b,0xc0,
                (unsigned char)(kind == SQ_NATIVE_MATH_FLOOR ? 0x09 : 0x0a)};
            CHECK(buf.size == sizeof(round) && !memcmp(buf.Bytes(),round,sizeof(round)), "SSE4.1 rounding direction");
        }
    }
    buf = {};
    CHECK(sqjit_native_emit_mov_xmm1_local_float(&buf, 1), "second floating argument emits");
    const unsigned char fp_arg[] = {sizeof(SQFloat) == 4 ? (unsigned char)0xf3 : (unsigned char)0xf2,
        0x0f, 0x10, 0x8d, (unsigned char)(-2 * (SQInteger)sizeof(SQInteger)), 0xff, 0xff, 0xff};
    CHECK(buf.size == sizeof(fp_arg) && !memcmp(buf.Bytes(), fp_arg, sizeof(fp_arg)),
        "XMM1 floating argument encoding");

    buf = {}; buf.cache_floats = true;
    CHECK(sqjit_native_emit_mov_local_float_const(&buf, 7, 1.5), "floating cache write");
    CHECK(buf.float_slots[0] == 7, "volatile XMM register assigned");
    const SQInteger moves = buf.size;
    const unsigned char xmm_copies[] = {0x0f, 0x28, 0xc2, 0x0f, 0x28, 0xca};
    CHECK(sqjit_native_emit_mov_xmm0_local_float(&buf, 7) &&
        sqjit_native_emit_mov_xmm1_local_float(&buf, 7) &&
        buf.size == moves + sizeof(xmm_copies) &&
        !memcmp(buf.Bytes() + moves, xmm_copies, sizeof(xmm_copies)),
        "cache reads overwrite the entire destination XMM register");
    for(int n=1; n<buf.FLOAT_REGISTERS; ++n) {
        CHECK(sqjit_native_emit_mov_local_float_const(&buf, 7+n, 2.5+n) &&
            buf.float_slots[n]==7+n, "fill every volatile float register");
    }
    CHECK(buf.FLOAT_REGISTERS == (SQJIT_ABI_WIN64 ? 4 : 6), "stay within the volatile low XMM registers");
    CHECK(sqjit_native_emit_call_rax(&buf), "cached float reconciled before helper ABI");
    for(auto slot : buf.float_slots) CHECK(slot == -1, "helper cannot retain volatile cached values");
    CHECK(sqjit_native_emit_mov_local_float_const(&buf, 7, 2.5) &&
        sqjit_native_emit_lea_rdx_mem(&buf, 7), "address exposure reconciles floating cache");
    for(auto slot : buf.float_slots) CHECK(slot != 7, "exposed address sees authoritative memory");

    buf = {};
    SQInteger forward = -1;
    CHECK(sqjit_native_emit_jmp_placeholder(&buf, &forward), "emit branch before buffer growth");
    while(buf.size < SQJitNativeCodeBuffer::INLINE_CAPACITY - 2)
        if(!sqjit_native_emit_u8(&buf, 0x90)) return 1;
    CHECK(sqjit_native_emit_i32(&buf, 0x01020304) && buf.Capacity() > SQJitNativeCodeBuffer::INLINE_CAPACITY &&
        buf.Bytes()[buf.size - 4] == 4 && buf.Bytes()[buf.size - 1] == 1,
        "an immediate crossing the inline boundary is contiguous");
    CHECK(sqjit_native_patch_i32(&buf, forward, buf.size - forward - 4) && buf.Bytes()[0] == 0xe9,
        "forward relocation survives buffer growth");
    CHECK(buf.Reserve(SQJitNativeCodeBuffer::MAX_CAPACITY - buf.size), "grow to the compilation budget");
    buf.size = SQJitNativeCodeBuffer::MAX_CAPACITY - 3;
    const SQInteger before = buf.size;
    CHECK(!sqjit_native_emit_i32(&buf, 1) && buf.size == before, "full buffer rejects 32-bit immediate");
    buf.size = SQJitNativeCodeBuffer::MAX_CAPACITY;
    CHECK(!sqjit_native_emit_u8(&buf, 0), "full buffer rejects byte");
    if(!rc) puts("[OK] x64 encoding and ABI contracts");
    return rc ? 1 : 0;
}
