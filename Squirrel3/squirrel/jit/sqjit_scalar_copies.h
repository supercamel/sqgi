#ifndef SQJIT_SCALAR_COPIES_H
#define SQJIT_SCALAR_COPIES_H
#include "sqbytecode.h"
#include "sqjit_numeric_ops.h"
#include <algorithm>
#include <vector>

// Inlining copies arguments into private slots. Forward those copies within
// each basic block, then let ordinary liveness remove unused assignments.
// A slot can also be overwritten implicitly, e.g. by an indexed cell store.
inline void sqjit_forward_scalar_copies(std::vector<SQInstruction> &code, const SQBytecodeAnalysis &a,
    SQInteger slots)
{
    std::vector<SQInteger> source(slots, -1);
    for(size_t ip=0; ip<code.size(); ++ip) {
        if(a.leaders[ip]) std::fill(source.begin(), source.end(), -1);
        auto &i = code[ip];
        auto read = [&](SQInteger r) { return source[r] < 0 ? r : source[r]; };
        switch(i.op) {
        case SQJIT_OP_TOFLOAT: case _OP_MOVE: case _OP_NEG: case _OP_NOT: case _OP_BWNOT:
            i._arg1 = read(i._arg1); break;
        case SQJIT_OP_MATH: case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD:
        case _OP_CMP: case _OP_BITW: case _OP_EQ: case _OP_NE:
            if((i.op != _OP_EQ && i.op != _OP_NE) || !i._arg3) i._arg1 = read(i._arg1);
            i._arg2 = read(i._arg2); break;
        case _OP_JZ: i._arg0 = read(i._arg0); break;
        case _OP_JCMP: i._arg0 = read(i._arg0); i._arg2 = read(i._arg2); break;
        case _OP_RETURN: if(i._arg0 != 255) i._arg1 = read(i._arg1); break;
        default: break;
        }
        const auto &writes = a.facts[ip].writes;
        for(SQInteger r=1; r<slots; ++r)
            if(source[r]>=0 && (writes.test(r) || writes.test(source[r]))) source[r]=-1;
        if(i.op == _OP_MOVE && i._arg0 != i._arg1) source[i._arg0]=i._arg1;
    }
}

// Remove private default initializers and argument shuffles overwritten
// before use. Keep branch offsets stable and preserve every arithmetic
// operation, including possible guard failures and floating-point effects.
inline void sqjit_simplify_object_copies(std::vector<SQInstruction> &code, SQInteger slots)
{
    SQBytecodeAnalysis analysis;
    if(!analysis.Build(code.data(),code.size(),slots)) return;
    sqjit_forward_scalar_copies(code,analysis,slots);
    for(int pass=0; pass<3; ++pass) {
        if(!analysis.Build(code.data(),code.size(),slots)) return;
        bool changed=false;
        for(size_t ip=0;ip<code.size();++ip) {
            auto &i=code[ip];
            if((i.op==_OP_MOVE || i.op==_OP_LOAD) && !analysis.live_in[ip+1].test(i._arg0)) {
                i=SQInstruction(_OP_LINE);
                changed=true;
            }
        }
        if(!changed) break;
    }
}

#endif
