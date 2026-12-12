// Private ABI for proven, effect-free integer self calls. The public entry
// owns the VM guards and is the only place that publishes a tagged result.
// RCX/RDX/R8 carry up to three arguments, RAX the result, CF a guard miss.
// No native frame on this path calls a helper or re-enters the VM.
namespace {
bool finish_proto(SQJitNativeCodeBuffer &buf, SQInteger status)
{
    return sqjit_native_emit_mov_rsp_rbp(&buf) &&
        sqjit_native_emit_pop_r15(&buf) && sqjit_native_emit_pop_r14(&buf) &&
        sqjit_native_emit_pop_rbx(&buf) && sqjit_native_emit_pop_r13(&buf) &&
        sqjit_native_emit_pop_r12(&buf) && sqjit_native_emit_pop_abi_preserved_arg_regs(&buf) &&
        sqjit_native_emit_pop_rbp(&buf) && sqjit_native_emit_mov_eax_i32(&buf,status) &&
        sqjit_native_emit_ret(&buf);
}

struct SelfCalls {
    SQJitNativeCodeBuffer &buf;
    SQInteger arity, entry, tail, inner_guards;
    SelfCalls(SQJitNativeCodeBuffer &buf, SQInteger parameters)
        : buf(buf), arity(parameters-1), entry(-1), tail(-1), inner_guards(-1) {}

    static bool eligible(SQFunctionProto *p, const SQBytecodeAnalysis &analysis) {
        if(p->_nparameters>4 || p->_stacksize>48) return false;
        // R13 normally points at the VM stack. Once it holds the remaining
        // depth, no operation may load 'this', access the VM or call a helper.
        for(SQInteger ip=0;ip<p->_ninstructions;++ip) {
            const auto &f=analysis.facts[ip];
            if(f.reads.test(0) || f.writes.test(0)) return false;
            switch(p->_instructions[ip].op) {
            case _OP_LOADINT: case _OP_LOADBOOL: case _OP_MOVE: case _OP_DMOVE:
            case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD:
            case _OP_BITW: case _OP_BWNOT: case _OP_NEG: case _OP_NOT:
            case _OP_INCL: case _OP_PINCL: case _OP_EQ: case _OP_NE: case _OP_CMP:
            case _OP_JCMP: case _OP_JZ: case _OP_JMP: case _OP_RETURN:
            case _OP_THROW: case SQJIT_OP_SELF_CALL: break;
            default: return false;
            }
        }
        return true;
    }
    bool arguments(SQInteger base) {
        return (arity < 1 || sqjit_native_emit_mov_rcx_mem(&buf,base+1)) &&
            (arity < 2 || sqjit_native_emit_mov_rdx_mem(&buf,base+2)) &&
            (arity < 3 || sqjit_native_emit_mov_r8_mem(&buf,base+3));
    }
    bool branch(SQJitNativeJcc cc, SQJitNativeReloc *guards, SQInteger &count) {
        SQInteger patch;
        return sqjit_native_emit_jcc_placeholder(&buf,cc,&patch) &&
            sqjit_native_record_reloc(guards,&count,MAX_FUNC_STACKSIZE+512,patch,-1);
    }
    bool begin(SQInteger frame_size, SQJitNativeReloc *guards, SQInteger &count) {
        // R13 is free after all VM arguments have been loaded. Bound the
        // private stack to 64 frames of at most 512 bytes plus saved registers.
        if(arity > 3 || frame_size > 512 || !arguments(0) ||
            !sqjit_native_emit_u8(&buf,0x41) || !sqjit_native_emit_u8(&buf,0xbd) ||
            !sqjit_native_emit_i32(&buf,64) || // mov r13d,64
            !sqjit_native_emit_u8(&buf,0xe8)) return false;
        SQInteger patch = buf.size;
        if(!sqjit_native_emit_i32(&buf,0) || !branch(SQ_JIT_JCC_B,guards,count) ||
            !sqjit_native_emit_store_out_integer_from_rax(&buf) ||
            !finish_proto(buf,SQ_JIT_NATIVE_RETURNED)) return false;
        entry = buf.size;
        inner_guards = count;
        if(!sqjit_native_patch_i32(&buf,patch,entry-patch-4) ||
            !sqjit_native_emit_push_rbx(&buf) || !sqjit_native_emit_push_r14(&buf) ||
            !sqjit_native_emit_push_r15(&buf) || !sqjit_native_emit_push_rbp(&buf) ||
            !sqjit_native_emit_mov_rbp_rsp(&buf) || !sqjit_native_emit_alloc_frame(&buf,frame_size) ||
            !sqjit_native_emit_u8(&buf,0x41) || !sqjit_native_emit_u8(&buf,0xff) ||
            !sqjit_native_emit_u8(&buf,0xcd) || // dec r13d
            !branch(SQ_JIT_JCC_E,guards,count)) return false;
        tail = buf.size;
        const SQInteger sources[] = {1,2,8};
        for(SQInteger n=0;n<arity;++n) {
            SQInteger dst = sqjit_native_pinned_slot_reg(&buf,n+1);
            if(dst<0 || !sqjit_native_emit_rex_w_rr(&buf,sources[n],dst) ||
                !sqjit_native_emit_u8(&buf,0x89) ||
                !sqjit_native_emit_modrm_rr(&buf,sources[n],dst)) return false;
        }
        return true;
    }
    bool invoke(const SQInstruction &i, SQJitNativeReloc *guards, SQInteger &count) {
        if(i._arg2 != arity+1 || !arguments(i._arg1)) return false;
        // Parallel argument moves finish before any pinned slot changes.
        // Tail calls reuse this frame, including its remaining depth budget.
        if(i._arg3) return sqjit_native_emit_u8(&buf,0xe9) &&
            sqjit_native_emit_i32(&buf,tail-buf.size-4);
        return sqjit_native_emit_u8(&buf,0xe8) && sqjit_native_emit_i32(&buf,entry-buf.size-4) &&
            branch(SQ_JIT_JCC_B,guards,count) &&
            (i._arg0 == 255 || sqjit_native_emit_mov_mem_rax(&buf,i._arg0));
    }
    bool finish(bool failed) {
        return sqjit_native_emit_mov_rsp_rbp(&buf) && sqjit_native_emit_pop_rbp(&buf) &&
            sqjit_native_emit_pop_r15(&buf) && sqjit_native_emit_pop_r14(&buf) &&
            sqjit_native_emit_pop_rbx(&buf) &&
            sqjit_native_emit_u8(&buf,0x41) && sqjit_native_emit_u8(&buf,0xff) &&
            sqjit_native_emit_u8(&buf,0xc5) && // inc r13d
            sqjit_native_emit_u8(&buf,failed ? 0xf9 : 0xf8) && // stc / clc
            sqjit_native_emit_ret(&buf);
    }
};
}
