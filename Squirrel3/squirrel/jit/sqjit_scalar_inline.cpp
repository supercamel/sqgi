#include "sqpcheader.h"
#include "sqvm.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqtable.h"
#include "sqbytecode.h"
#include "sqjit_leaf.h"
#include "sqjit_numeric_ops.h"
#include "sqjit_scalar_inline.h"
#include <algorithm>

namespace {
struct CallSite {
    SQInteger prepare = -1;
    SQFunctionProto *callee = nullptr;
    bool self_call = false;
};
struct Fixup { SQInteger instruction, target; };
// Leaf eligibility validates every operand before this remapping runs.
SQInstruction remap(SQInstruction i, SQInteger base, SQInteger literals) {
    switch(i.op) {
    case _OP_LINE: case _OP_JMP: break;
    case _OP_LOAD: i._arg0 += base; i._arg1 += literals; break;
    case _OP_DLOAD: i._arg0 += base; i._arg2 += base; i._arg1 += literals; i._arg3 += literals; break;
    case _OP_LOADINT: case _OP_LOADBOOL: case _OP_LOADFLOAT: i._arg0 += base; break;
    case _OP_MOVE: case _OP_NEG: case _OP_BWNOT: case _OP_NOT: case SQJIT_OP_TOFLOAT: i._arg0 += base; i._arg1 += base; break;
    case _OP_GETOUTER: i._arg0 += base; break;
    case _OP_DMOVE: i._arg0 += base; i._arg1 += base; i._arg2 += base; i._arg3 += base; break;
    case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD: case _OP_BITW: case _OP_CMP: case SQJIT_OP_MATH:
        i._arg0 += base; i._arg1 += base; i._arg2 += base; break;
    case _OP_INCL: case _OP_PINCL:
        if(i._arg0 != 0xff) i._arg0 += base;
        i._arg1 += base; break;
    case _OP_EQ: case _OP_NE:
        i._arg0 += base; i._arg2 += base; i._arg1 += i._arg3 ? literals : base; break;
    case _OP_JZ: i._arg0 += base; break;
    case _OP_JCMP: case _OP_AND: case _OP_OR: i._arg0 += base; i._arg2 += base; break;
    case _OP_GET: i._arg0 += base; i._arg1 += base; i._arg2 += base; break;
    case _OP_GETK: i._arg0 += base; i._arg1 += literals; i._arg2 += base; break;
    case _OP_SET:
        if(i._arg0 != 0xff) i._arg0 += base;
        i._arg1 += base; i._arg2 += base; i._arg3 += base; break;
    case _OP_COMPARITH: {
        if(i._arg0 != 0xff) i._arg0 += base;
        SQInteger s = (SQInteger)(((SQUnsignedInteger)i._arg1 & 0xFFFF0000u) >> 16) + base;
        SQInteger v = (SQInteger)(i._arg1 & 0x0000FFFFu) + base;
        i._arg1 = (SQInt32)((((SQUnsignedInteger)s) << 16) | ((SQUnsignedInteger)v & 0xFFFFu));
        i._arg2 += base; break;
    }
    case _OP_NEWOBJ: i._arg0 += base; break;
    case _OP_APPENDARRAY:
        i._arg0 += base;
        if(i._arg2 == AAT_STACK) i._arg1 += base;
        else if(i._arg2 == AAT_LITERAL) i._arg1 += literals;
        break;
    case _OP_PREPCALLK:
        i._arg0 += base; i._arg1 += literals;
        if(i._arg2 != 0) i._arg2 += base;
        i._arg3 += base; break;
    case _OP_CALL:
        if(i._arg0 != 0xff) i._arg0 += base;
        i._arg1 += base; i._arg2 += base; break;
    default: assert(false); break;
    }
    return i;
}
bool is_string_leaf_callee(SQFunctionProto *p) {
    if(!p || p->_bgenerator || p->_varparams || p->_ndefaultparams || p->_noutervalues ||
       p->_ninstructions <= 0 || p->_ninstructions > 256 || p->_stacksize <= 0 ||
       p->_stacksize > SQJitLeafPlan::MAX_SCALAR_SLOTS) return false;
    bool has_string_op = false;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        const auto &i = p->_instructions[ip];
        switch(i.op) {
        case _OP_LINE: case _OP_LOADINT: case _OP_LOADFLOAT: case _OP_LOADBOOL:
        case _OP_LOAD: case _OP_DLOAD: case _OP_MOVE: case _OP_DMOVE:
        case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD: case _OP_NEG:
        case _OP_BITW: case _OP_BWNOT: case _OP_NOT: case _OP_AND: case _OP_OR:
        case _OP_EQ: case _OP_NE: case _OP_CMP: case _OP_JCMP: case _OP_JZ: case _OP_JMP:
        case _OP_RETURN: case _OP_INCL: case _OP_PINCL:
            break;
        case _OP_GET: case _OP_GETK: case _OP_SET: case _OP_COMPARITH:
        case _OP_NEWOBJ: case _OP_APPENDARRAY:
            if(i.op == _OP_NEWOBJ && i._arg3 != NOT_ARRAY) return false;
            has_string_op = true;
            break;
        case _OP_PREPCALLK: {
            if(i._arg1 < 0 || i._arg1 >= p->_nliterals || sq_type(p->_literals[i._arg1]) != OT_STRING) return false;
            SQString *k = _string(p->_literals[i._arg1]);
            bool ok_len = (k->_len == 3 && memcmp(k->_val, _SC("len"), 3 * sizeof(SQChar)) == 0);
            bool ok_arr = (i._arg2 == 0 && k->_len == 5 && memcmp(k->_val, _SC("array"), 5 * sizeof(SQChar)) == 0);
            if(!ok_len && !ok_arr) return false;
            has_string_op = true;
            break;
        }
        case _OP_CALL:
            if(i._arg3 < 1 || i._arg3 > 3) return false;
            has_string_op = true;
            break;
        default:
            return false;
        }
    }
    return has_string_op;
}
}
bool SQJitScalarInlinePlan::Build(SQFunctionProto *p, SQObjectPtr *entry, SQClosure *closure) {
    bindings.clear(); numeric_bindings.clear(); temporary_writes.clear(); lowered.Null();
    param_closure = SQJitParamClosureBinding(); has_self_calls = false;
    if(!p || !entry || !closure || closure->_env || p->_bgenerator || p->_varparams ||
       p->_ndefaultparams || p->_noutervalues || p->_nparameters < 1 ||
       p->_nparameters > SQJitLeafPlan::MAX_PARAMETERS || p->_nparameters > p->_stacksize || p->_ninstructions > 512 ||
       p->_stacksize <= 0 || p->_stacksize > SQJitLeafPlan::MAX_SCALAR_SLOTS ||
       sq_type(entry[0]) != OT_TABLE) return false;
    SQBytecodeAnalysis analysis;
    if(!analysis.Build(p->_instructions, p->_ninstructions, p->_stacksize)) return false;
    std::vector<CallSite> sites(p->_ninstructions);
    std::vector<bool> preparations(p->_ninstructions, false);
    std::vector<SQInstruction> prep_replacements(p->_ninstructions, SQInstruction(_OP_LINE));
    std::vector<SQObjectPtr> lowered_callees;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        const auto &i = p->_instructions[ip];
        if(analysis.facts[ip].writes.test(0) || analysis.facts[ip].target >= p->_ninstructions) return false;
        if(i.op != _OP_CALL && i.op != _OP_TAILCALL) continue;
        if(i._arg3 < 1 || i._arg3 > SQJitLeafPlan::MAX_PARAMETERS) return false;
        // Check for a direct call to an invariant OT_CLOSURE parameter (e.g. fn(x)),
        // including Squirrel's DMOVE(tmp, param, base, 0) peephole.
        {
            SQInteger param_reg = -1, cprep = -1, rprep = -1;
            if(i._arg1 >= 1 && i._arg1 < p->_nparameters && sq_type(entry[i._arg1]) == OT_CLOSURE) {
                param_reg = i._arg1;
            } else {
                SQInteger p_at = ip - 1;
                while(p_at >= 0) {
                    if(analysis.leaders[p_at + 1]) { p_at = -1; break; }
                    if(analysis.facts[p_at].writes.test(i._arg1)) break;
                    --p_at;
                }
                if(p_at >= 0 && !preparations[p_at]) {
                    const auto &pi = p->_instructions[p_at];
                    if(pi.op == _OP_DMOVE && pi._arg0 == i._arg1 && pi._arg2 == i._arg2 && pi._arg3 == 0 &&
                       pi._arg1 >= 1 && pi._arg1 < p->_nparameters && sq_type(entry[pi._arg1]) == OT_CLOSURE) {
                        param_reg = pi._arg1; rprep = p_at;
                    } else if(pi.op == _OP_MOVE && pi._arg0 == i._arg1 &&
                              pi._arg1 >= 1 && pi._arg1 < p->_nparameters && sq_type(entry[pi._arg1]) == OT_CLOSURE) {
                        param_reg = pi._arg1; cprep = p_at;
                    }
                }
            }
            if(param_reg >= 1) {
                if(param_closure.param >= 0 && param_closure.param != param_reg) return false;
                SQClosure *callee = _closure(entry[param_reg]);
                if(callee->_env || callee->_function->_nparameters != i._arg3 ||
                   callee->_function == p || !SQJitLeafPlan::Eligible(callee->_function, true))
                    return false;
                SQFunctionProto *callee_proto = callee->_function;
                if(rprep < 0) {
                    SQInteger p_at = ip - 1;
                    while(p_at >= 0) {
                        if(analysis.leaders[p_at + 1]) return false;
                        if(analysis.facts[p_at].writes.test(i._arg2)) break;
                        --p_at;
                    }
                    if(p_at < 0 || preparations[p_at] || p_at == cprep) return false;
                    const auto &rp = p->_instructions[p_at];
                    if((rp.op == _OP_MOVE && rp._arg0 == i._arg2 && rp._arg1 == 0) ||
                       (rp.op == _OP_LOADNULLS && rp._arg0 == i._arg2 && rp._arg1 == 1)) {
                        rprep = p_at;
                    } else if(rp.op == _OP_DMOVE && rp._arg0 == i._arg2 && rp._arg1 == 0 && rp._arg2 != rp._arg0) {
                        rprep = p_at;
                        prep_replacements[p_at] = SQInstruction(_OP_MOVE, rp._arg2, rp._arg3);
                    } else if(rp.op == _OP_DMOVE && rp._arg2 == i._arg2 && rp._arg3 == 0 && rp._arg0 != rp._arg2) {
                        rprep = p_at;
                        prep_replacements[p_at] = SQInstruction(_OP_MOVE, rp._arg0, rp._arg1);
                    } else return false;
                }
                // Verify parameter register is never overwritten or read outside these preps/calls.
                for(SQInteger at = 0; at < p->_ninstructions; ++at) {
                    if(analysis.facts[at].writes.test(param_reg)) return false;
                    if(analysis.facts[at].reads.test(param_reg)) {
                        const auto &op = p->_instructions[at];
                        bool ok_read = ((op.op == _OP_CALL || op.op == _OP_TAILCALL) && op._arg1 == param_reg) ||
                                       (op.op == _OP_DMOVE && op._arg1 == param_reg && op._arg3 == 0) ||
                                       (op.op == _OP_MOVE && op._arg1 == param_reg);
                        if(!ok_read) return false;
                    }
                }
                SQInteger earliest = cprep >= 0 ? std::min(cprep, rprep) : rprep;
                for(SQInteger at = earliest + 1; at < ip; ++at) {
                    if(at == cprep || at == rprep) continue;
                    if(analysis.facts[at].reads.test(i._arg2)) return false;
                    if(i._arg1 != param_reg && analysis.facts[at].reads.test(i._arg1)) return false;
                }
                if(i.op != _OP_TAILCALL && ip + 1 < p->_ninstructions) {
                    if(i._arg2 != i._arg0 && analysis.live_in[ip + 1].test(i._arg2)) return false;
                    if(i._arg1 != param_reg && i._arg1 != i._arg0 && analysis.live_in[ip + 1].test(i._arg1)) return false;
                }
                if(param_closure.param < 0) {
                    std::vector<SQJitSlotKind> okinds;
                    std::vector<SQInteger> otypes;
                    for(SQInteger oi = 0; oi < callee_proto->_noutervalues; ++oi) {
                        const SQObjectPtr &ov = callee->_outervalues[oi];
                        if(sq_type(ov) != OT_OUTER || !_outer(ov)->_valptr) return false;
                        auto ot = sq_type(*_outer(ov)->_valptr);
                        if(ot != OT_INTEGER && ot != OT_FLOAT && ot != OT_BOOL) return false;
                        okinds.push_back(ot == OT_INTEGER ? SQ_JIT_SLOT_INT : ot == OT_FLOAT ? SQ_JIT_SLOT_FLOAT : SQ_JIT_SLOT_BOOL);
                        otypes.push_back((SQInteger)ot);
                    }
                    param_closure.param = param_reg;
                    param_closure.proto = SQObjectPtr(callee_proto);
                    param_closure.outer_kinds = std::move(okinds);
                    param_closure.outer_types = std::move(otypes);
                }
                sites[ip].prepare = rprep; sites[ip].callee = callee_proto;
                preparations[rprep] = true;
                if(cprep >= 0) preparations[cprep] = true;
                continue;
            }
        }
        // Only accept an unambiguous PREPCALLK in the same basic block. No
        // predecessor can skip preparation or replace the callable/receiver.
        SQInteger prep = ip - 1;
        while(prep >= 0) {
            if(analysis.leaders[prep + 1]) return false;
            if(analysis.facts[prep].writes.test(i._arg1)) break;
            if(analysis.facts[prep].writes.test(i._arg2)) return false;
            --prep;
        }
        if(prep < 0 || preparations[prep]) return false;
        const auto &prepare = p->_instructions[prep];
        if(prepare.op != _OP_PREPCALLK || prepare._arg2 != 0 || prepare._arg3 != i._arg2 ||
           prepare._arg0 == prepare._arg3 || prepare._arg1 < 0 || prepare._arg1 >= p->_nliterals)
            return false;
        // Prepared managed values must not escape into scalar expressions or
        // remain live after the call. Nested argument calls may still be pure.
        for(SQInteger at = prep + 1; at < ip; ++at)
            if(analysis.facts[at].reads.test(prepare._arg0) || analysis.facts[at].reads.test(prepare._arg3))
                return false;
        if(i.op != _OP_TAILCALL && ip + 1 < p->_ninstructions)
            for(SQInteger slot : {(SQInteger)prepare._arg0, (SQInteger)prepare._arg3})
                if(slot != i._arg0 && analysis.live_in[ip + 1].test(slot)) return false;
        const auto &key = p->_literals[prepare._arg1];
        SQObjectPtr value;
        if(sq_type(key) != OT_STRING || !_table(entry[0])->GetRaw(key, value) || sq_type(value) != OT_CLOSURE)
            return false;
        SQClosure *callee = _closure(value);
        if(callee->_env || callee->_function->_nparameters != i._arg3) return false;
        SQFunctionProto *callee_proto = callee->_function;
        bool is_self = callee == closure && callee_proto == p;
        if(is_self) {
            has_self_calls = true;
        } else {
            if(!SQJitLeafPlan::Eligible(callee_proto)) {
                SQJitNumericPlan callee_numeric;
                if(callee_numeric.Build(callee_proto, entry, callee, {}) &&
                   SQJitLeafPlan::Eligible(callee_numeric.Lowered(), true)) {
                    callee_proto = callee_numeric.Lowered();
                    lowered_callees.push_back(SQObjectPtr(callee_proto));
                    for(const auto &nb : callee_numeric.bindings) {
                        bool dup = false;
                        for(const auto &ex : numeric_bindings)
                            if(ex.kind == nb.kind && sq_type(ex.key) == sq_type(nb.key) && _rawval(ex.key) == _rawval(nb.key)) { dup = true; break; }
                        if(!dup) numeric_bindings.push_back(nb);
                    }
                } else if(!is_string_leaf_callee(callee_proto)) {
                    return false;
                }
            }
            for(SQInteger at = 0; at < callee_proto->_ninstructions; ++at) {
                const auto &op = callee_proto->_instructions[at];
                if((op.op == _OP_EQ || op.op == _OP_NE) && op._arg3 &&
                   (op._arg1 < 0 || op._arg1 >= callee_proto->_nliterals)) return false;
            }
        }
        SQJitScalarBinding binding;
        binding.key = key;
        binding.target = SQObjectPtr(callee->GetWeakRef(OT_CLOSURE));
        bool duplicate = false;
        for(const auto &existing : bindings) {
            if(sq_type(existing.key) == sq_type(key) && _rawval(existing.key) == _rawval(key)) {
                duplicate = true;
                break;
            }
        }
        if(!duplicate) bindings.push_back(binding);
        sites[ip].prepare = prep; sites[ip].callee = is_self ? nullptr : callee_proto; sites[ip].self_call = is_self;
        preparations[prep] = true;
    }
    if(bindings.empty() && param_closure.param < 0) return false;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip)
        if(p->_instructions[ip].op == _OP_PREPCALLK && !preparations[ip]) return false;
    std::vector<SQInstruction> code;
    std::vector<SQObjectPtr> literals(p->_literals, p->_literals + p->_nliterals);
    std::vector<SQInteger> offsets(p->_ninstructions);
    std::vector<Fixup> branches;
    SQInteger slots = p->_stacksize;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        offsets[ip] = code.size();
        const auto &i = p->_instructions[ip];
        if(preparations[ip]) { temporary_writes.push_back(code.size()); code.push_back(prep_replacements[ip]); continue; }
        if(sites[ip].self_call) {
            code.push_back(SQInstruction(SQJIT_OP_SELF_CALL, i.op == _OP_TAILCALL ? 255 : (SQInteger)i._arg0,
                i._arg2, i._arg3, i.op == _OP_TAILCALL ? 1 : 0));
            continue;
        }
        SQFunctionProto *callee = sites[ip].callee;
        if(!callee) {
            if(analysis.facts[ip].target >= 0) branches.push_back({(SQInteger)code.size(), analysis.facts[ip].target});
            code.push_back(i); continue;
        }
        SQInteger base = slots;
        slots += callee->_stacksize;
        SQInteger result = (i.op == _OP_TAILCALL || i._arg0 == 255) ? slots++ : (SQInteger)i._arg0;
        if(slots > SQJitLeafPlan::MAX_SCALAR_SLOTS) return false;
        SQInteger literal_base = literals.size();
        if(literal_base + callee->_nliterals > 255) return false; // DLOAD's second index is one byte.
        literals.insert(literals.end(), callee->_literals, callee->_literals + callee->_nliterals);
        // Isolate every parameter from the caller: helpers may overwrite them.
        for(SQInteger n = 1; n < i._arg3; ++n)
            code.push_back(SQInstruction(_OP_MOVE, base + n, i._arg2 + n));
        std::vector<SQInteger> leaf_offsets(callee->_ninstructions);
        std::vector<Fixup> leaf_branches;
        std::vector<SQInteger> returns;
        for(SQInteger at = 0; at < callee->_ninstructions; ++at) {
            leaf_offsets[at] = code.size();
            const auto &op = callee->_instructions[at];
            if(op.op == _OP_RETURN) {
                if(op._arg0 == 255) {
                    // Ignore an unreachable trailing implicit return (e.g. after explicit return).
                    bool targeted = false;
                    for(SQInteger k = 0; k < callee->_ninstructions; ++k) {
                        SQInteger t;
                        if(sq_bytecode_branch_target(callee->_instructions[k], k, t) && t == at) { targeted = true; break; }
                    }
                    if(at > 0 && callee->_instructions[at - 1].op == _OP_RETURN && !targeted) {
                        code.push_back(SQInstruction(_OP_LINE));
                        continue;
                    }
                    return false;
                }
                code.push_back(SQInstruction(_OP_MOVE, result, base + op._arg1));
                returns.push_back(code.size()); code.push_back(SQInstruction(_OP_JMP));
            } else {
                SQInteger target;
                if(sq_bytecode_branch_target(op, at, target)) leaf_branches.push_back({(SQInteger)code.size(), target});
                code.push_back(remap(op, base, literal_base));
            }
        }
        for(const auto &branch : leaf_branches)
            code[branch.instruction]._arg1 = leaf_offsets[branch.target] - branch.instruction - 1;
        for(SQInteger at : returns) code[at]._arg1 = code.size() - at - 1;
        if(i.op == _OP_TAILCALL) code.push_back(SQInstruction(_OP_RETURN, 1, result));
        if(code.size() > 512) return false;
    }
    for(const auto &branch : branches)
        code[branch.instruction]._arg1 = offsets[branch.target] - branch.instruction - 1;
    if(code.empty() || code.size() > 512) return false;
    auto result = SQFunctionProto::Create(p->_sharedstate, code.size(), literals.size(), p->_nparameters,
        0, param_closure.param >= 0 ? (SQInteger)param_closure.outer_types.size() : 0, 0, 0, 0);
    if(!result) return false;
    lowered = SQObjectPtr(result);
    result->_stacksize = slots; result->_bgenerator = false; result->_varparams = 0;
    result->_name = p->_name; result->_sourcename = p->_sourcename;
    std::copy(code.begin(), code.end(), result->_instructions);
    std::copy(literals.begin(), literals.end(), result->_literals);
    return true;
}
SQFunctionProto *SQJitScalarInlinePlan::Lowered() const {
    return sq_type(lowered) == OT_FUNCPROTO ? _funcproto(lowered) : nullptr;
}
