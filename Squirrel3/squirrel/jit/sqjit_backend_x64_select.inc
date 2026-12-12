// If-conversion for small integer expressions with a common destination.
// Each arm starts with a materialized input and applies literal operations.
// No calls, observable writes, guards or trapping arithmetic may be moved.
namespace {
struct IntegerSelect {
    struct Arm {
        struct Step { SQOpcode op; unsigned char bit; SQInteger value; };
        Step steps[4];
        SQInteger count = 0, source = -1, result = -1;

        bool match(SQFunctionProto *p, SQInteger first, SQInteger end, SQSlotSet &written,
                   const SQJitSlotState *slots) {
            if(end <= first || end-first > 8 || (end-first)%2) return false;
            for(SQInteger ip=first; ip<end; ip+=2) {
                const auto &load=p->_instructions[ip], &op=p->_instructions[ip+1];
                SQInteger v;
                if(load.op == _OP_LOADINT) v = sqjit_loadint_value(load);
                else if(load.op == _OP_LOAD && load._arg1 >= 0 && load._arg1 < p->_nliterals &&
                        sq_type(p->_literals[load._arg1]) == OT_INTEGER)
                    v = _integer(p->_literals[load._arg1]);
                else return false;
                if(op._arg1 != load._arg0 || op._arg2 == load._arg0) return false;
                switch(op.op) {
                case _OP_BITW:
                    if(op._arg3 != BW_AND && op._arg3 != BW_OR && op._arg3 != BW_XOR &&
                       op._arg3 != BW_SHIFTL && op._arg3 != BW_SHIFTR && op._arg3 != BW_USHIFTR)
                        return false;
                    break;
                case _OP_ADD: case _OP_SUB: case _OP_MUL:
                    if(!sqjit_native_is_int32(v)) return false;
                    break;
                default: return false;
                }
                if(count == 0) {
                    source = op._arg2;
                    if(slots[source].kind != SQ_JIT_SLOT_INT || !slots[source].int_materialized) return false;
                } else if(op._arg2 != result) return false;
                result = op._arg0;
                written.set(load._arg0);
                written.set(result);
                steps[count++] = {(SQOpcode)op.op, op._arg3, v};
            }
            return true;
        }

        bool emit(SQJitNativeCodeBuffer &buf) const {
            if(!sqjit_native_emit_mov_rax_mem(&buf, source)) return false;
            for(SQInteger n=0; n<count; ++n) {
                const auto &s=steps[n];
                bool ok;
                switch(s.op) {
                case _OP_BITW: ok=sqjit_native_emit_bitwise_rax(&buf,s.bit,-1,&s.value); break;
                case _OP_ADD: ok=sqjit_native_emit_add_rax_i32(&buf,s.value); break;
                case _OP_SUB: ok=sqjit_native_emit_sub_rax_i32(&buf,s.value); break;
                case _OP_MUL: ok=sqjit_native_emit_imul_rax_i32(&buf,s.value); break;
                default: return false;
                }
                if(!ok) return false;
            }
            return true;
        }
    } yes, no;
    SQInteger join;

    bool match(SQFunctionProto *p, SQInteger ip, const SQBytecodeAnalysis &a,
               const SQJitNativeCodeBuffer &buf, const SQJitSlotState *slots) {
        SQInteger other=a.facts[ip].target;
        if(other < ip+4 || other >= p->_ninstructions || p->_instructions[other-1].op != _OP_JMP)
            return false;
        join=a.facts[other-1].target;
        if(join <= other || join >= p->_ninstructions) return false;
        const auto &condition=slots[p->_instructions[ip]._arg0];
        if(!condition.int_materialized ||
           (condition.kind != SQ_JIT_SLOT_INT && condition.kind != SQ_JIT_SLOT_BOOL)) return false;
        for(auto slot : buf.float_slots) if(slot >= 0) return false;
        SQSlotSet written;
        if(!yes.match(p,ip+1,other-1,written,slots) || !no.match(p,other,join,written,slots) ||
           yes.result != no.result) return false;
        written.reset(yes.result);
        if((written & a.live_in[join]).any()) return false;
        // Even an edge to the first instruction of an arm would bypass
        // the condition. These labels disappear along with the branch.
        for(SQInteger n=0; n<p->_ninstructions; ++n)
            if(n != ip && a.facts[n].target > ip && a.facts[n].target < join) return false;
        return true;
    }

    bool emit(SQJitNativeCodeBuffer &buf, SQInteger condition) const {
        if(!yes.emit(buf) || !sqjit_native_emit_u8(&buf,0x48) ||
           !sqjit_native_emit_u8(&buf,0x89) || !sqjit_native_emit_u8(&buf,0xc2) || // mov rdx,rax
           !no.emit(buf) || !sqjit_native_emit_mov_rcx_mem(&buf,condition) ||
           !sqjit_native_emit_cmp_rcx_i32(&buf,0)) return false;
        for(unsigned char b : {0x48,0x0f,0x45,0xc2}) // cmovne rax,rdx
            if(!sqjit_native_emit_u8(&buf,b)) return false;
        return sqjit_native_emit_mov_mem_rax(&buf,yes.result);
    }
};
}
