#include "sqpcheader.h"
#include "sqvm.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqtable.h"
#include "sqbytecode.h"
#include "sqjit_leaf.h"
#include "sqjit_context.h"
#include "sqjit_numeric_ops.h"
#include "sqjit_scalar_inline.h"
#include <algorithm>

namespace {
struct CallSite {
    SQInteger prepare = -1;
    SQFunctionProto *callee = nullptr;
    SQClosure *callee_closure = nullptr;
    bool self_call = false;
    bool generator_foreach = false;
    SQInteger fe_ip = -1;
    SQInteger fe_exit_ip = -1;
};
struct Fixup { SQInteger instruction, target; };
// Leaf eligibility validates every operand before this remapping runs.
SQInstruction remap(SQInstruction i, SQInteger base, SQInteger literals) {
    switch(i.op) {
    case _OP_LINE: case _OP_JMP: break;
    case _OP_LOAD: i._arg0 += base; i._arg1 += literals; break;
    case _OP_DLOAD: i._arg0 += base; i._arg2 += base; i._arg1 += literals; i._arg3 += literals; break;
    case _OP_LOADINT: case _OP_LOADBOOL: case _OP_LOADFLOAT: case _OP_LOADNULLS: i._arg0 += base; break;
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
    case _OP_THROW: i._arg0 += base; break;
    default: assert(false); break;
    }
    return i;
}
bool is_generator_callee_supported(SQFunctionProto *p) {
    if(!p || !p->_bgenerator || p->_varparams || p->_ndefaultparams || p->_noutervalues ||
       p->_ninstructions <= 0 || p->_ninstructions > 128 || p->_stacksize <= 0 ||
       p->_stacksize > SQJitLeafPlan::MAX_SCALAR_SLOTS) return false;
    int yields = 0;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        const auto &i = p->_instructions[ip];
        switch(i.op) {
        case _OP_LINE: case _OP_LOADINT: case _OP_LOADFLOAT: case _OP_LOADBOOL: case _OP_LOADNULLS:
        case _OP_LOAD: case _OP_DLOAD: case _OP_MOVE: case _OP_DMOVE:
        case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD: case _OP_NEG:
        case _OP_BITW: case _OP_BWNOT: case _OP_NOT: case _OP_AND: case _OP_OR:
        case _OP_EQ: case _OP_NE: case _OP_CMP: case _OP_JCMP: case _OP_JZ: case _OP_JMP:
        case _OP_RETURN: case _OP_INCL: case _OP_PINCL:
            break;
        case _OP_YIELD:
            if(++yields > 4) return false;
            if(i._arg1 == MAX_FUNC_STACKSIZE) return false;
            break;
        default:
            return false;
        }
    }
    return yields > 0;
}
bool is_inline_callee_supported(SQFunctionProto *p) {
    if(!p || p->_bgenerator || p->_noutervalues ||
       (p->_varparams && p->_ndefaultparams) ||
       p->_ninstructions <= 0 || p->_ninstructions > 256 || p->_stacksize <= 0 ||
       p->_stacksize > SQJitLeafPlan::MAX_SCALAR_SLOTS) return false;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        const auto &i = p->_instructions[ip];
        switch(i.op) {
        case _OP_LINE: case _OP_LOADINT: case _OP_LOADFLOAT: case _OP_LOADBOOL: case _OP_LOADNULLS:
        case _OP_LOAD: case _OP_DLOAD: case _OP_MOVE: case _OP_DMOVE:
        case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD: case _OP_NEG:
        case _OP_BITW: case _OP_BWNOT: case _OP_NOT: case _OP_AND: case _OP_OR:
        case _OP_EQ: case _OP_NE: case _OP_CMP: case _OP_JCMP: case _OP_JZ: case _OP_JMP:
        case _OP_RETURN: case _OP_INCL: case _OP_PINCL:
        case _OP_THROW:
            break;
        case _OP_GET: case _OP_GETK: case _OP_SET: case _OP_COMPARITH:
        case _OP_NEWOBJ: case _OP_APPENDARRAY:
            if(i.op == _OP_NEWOBJ && i._arg3 != NOT_ARRAY) return false;
            break;
        case _OP_PREPCALLK: {
            if(i._arg1 < 0 || i._arg1 >= p->_nliterals || sq_type(p->_literals[i._arg1]) != OT_STRING) return false;
            SQString *k = _string(p->_literals[i._arg1]);
            bool ok_len = (k->_len == 3 && memcmp(k->_val, _SC("len"), 3 * sizeof(SQChar)) == 0);
            bool ok_arr = (i._arg2 == 0 && k->_len == 5 && memcmp(k->_val, _SC("array"), 5 * sizeof(SQChar)) == 0);
            if(!ok_len && !ok_arr) return false;
            break;
        }
        case _OP_CALL:
            if(i._arg3 < 1 || i._arg3 > 3) return false;
            break;
        default:
            return false;
        }
    }
    return true;
}
}
bool SQJitScalarInlinePlan::Build(SQFunctionProto *p, SQObjectPtr *entry, SQClosure *closure, bool defer_factories) {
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
    std::vector<bool> factories(p->_ninstructions, false);
    bool has_factory = false;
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
        if(prep < 0 || preparations[prep] || factories[prep]) return false;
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
        if(callee->_env) return false;
        SQFunctionProto *callee_proto = callee->_function;
        // Expand higher-order helpers first. Keep both halves of a factory
        // call intact for the closure pass to validate, bind and scalarize.
        if(defer_factories && callee_proto->_nfunctions && i.op == _OP_CALL &&
           !callee_proto->_bgenerator && !callee_proto->_noutervalues &&
           callee_proto != p && i._arg0 != 255) {
            factories[prep] = true;
            has_factory = true;
            continue;
        }
        if(callee_proto->_varparams) {
            if(callee_proto->_ndefaultparams != 0) return false;
            SQInteger fixed = callee_proto->_nparameters - 1;
            if(i._arg3 < fixed || i._arg3 - fixed > 32) return false;
        } else if(callee_proto->_nparameters != i._arg3) {
            SQInteger diff = callee_proto->_nparameters - i._arg3;
            if(!callee_proto->_ndefaultparams || diff <= 0 || diff > callee_proto->_ndefaultparams) return false;
            for(SQInteger dn = callee_proto->_ndefaultparams - diff; dn < callee_proto->_ndefaultparams; ++dn) {
                auto dt = sq_type(callee->_defaultparams[dn]);
                if(dt != OT_INTEGER && dt != OT_FLOAT && dt != OT_BOOL && dt != OT_NULL) return false;
            }
        }
        bool is_self = callee == closure && callee_proto == p;
        bool is_gen_fe = false;
        SQInteger gen_fe_ip = -1, gen_exit_ip = -1;
        if(is_self) {
            if(callee_proto->_varparams || callee_proto->_ndefaultparams || callee_proto->_nparameters != i._arg3)
                return false;
            has_self_calls = true;
        } else if(callee_proto->_bgenerator) {
            if(i.op != _OP_CALL || i._arg0 == 255 || !is_generator_callee_supported(callee_proto)) return false;
            // Match CALL container -> LOADNULLS* -> FOREACH container -> POSTFOREACH -> body -> JMP fe_ip.
            SQInteger container = i._arg0;
            SQInteger fe = ip + 1;
            while(fe < p->_ninstructions && p->_instructions[fe].op == _OP_LOADNULLS) ++fe;
            if(fe + 2 >= p->_ninstructions || p->_instructions[fe].op != _OP_FOREACH ||
               p->_instructions[fe]._arg0 != container || p->_instructions[fe + 1].op != _OP_POSTFOREACH)
                return false;
            SQInteger exit_ip = fe + 1 + p->_instructions[fe]._arg1;
            if(exit_ip <= fe + 2 || exit_ip >= p->_ninstructions) return false;
            SQInteger jmp_ip = exit_ip - 1;
            if(p->_instructions[jmp_ip].op != _OP_JMP || analysis.facts[jmp_ip].target != fe) return false;
            if(exit_ip - (fe + 2) > 64) return false;
            if(analysis.live_in[exit_ip].test(container)) return false;
            for(SQInteger k = fe + 2; k < jmp_ip; ++k) {
                const auto &kf = analysis.facts[k];
                if(kf.writes.test(container) || kf.reads.test(container)) return false;
                if(kf.target >= 0 && kf.target != fe && kf.target != exit_ip && (kf.target < fe + 2 || kf.target >= jmp_ip))
                    return false;
            }
            for(SQInteger k = 0; k < p->_ninstructions; ++k) {
                if(k >= ip && k <= jmp_ip) continue;
                SQInteger t = analysis.facts[k].target;
                if(t > ip && t <= jmp_ip) return false;
            }
            is_gen_fe = true;
            gen_fe_ip = fe;
            gen_exit_ip = exit_ip;
        } else {
            if(!SQJitLeafPlan::Eligible(callee_proto)) {
                SQJitNumericPlan callee_numeric;
                if(!callee_proto->_varparams && !callee_proto->_ndefaultparams &&
                   callee_numeric.Build(callee_proto, entry, callee, {}) &&
                   SQJitLeafPlan::Eligible(callee_numeric.Lowered(), true)) {
                    callee_proto = callee_numeric.Lowered();
                    lowered_callees.push_back(SQObjectPtr(callee_proto));
                    for(const auto &nb : callee_numeric.bindings) {
                        bool dup = false;
                        for(const auto &ex : numeric_bindings)
                            if(ex.kind == nb.kind && sq_type(ex.key) == sq_type(nb.key) && _rawval(ex.key) == _rawval(nb.key)) { dup = true; break; }
                        if(!dup) numeric_bindings.push_back(nb);
                    }
                } else if(!is_inline_callee_supported(callee_proto)) {
                    return false;
                }
            }
            for(SQInteger at = 0; at < callee_proto->_ninstructions; ++at) {
                const auto &op = callee_proto->_instructions[at];
                const auto facts = sq_bytecode_facts(op, at, callee_proto->_stacksize);
                SQInteger target;
                if(!facts.valid || facts.writes.test(0) ||
                   (sq_bytecode_branch_target(op, at, target) && (target < 0 || target >= callee_proto->_ninstructions)))
                    return false;
                // The private argument window has no copy of the root table.
                // Only receiver preparations can refer to it directly.
                if(facts.reads.test(0) && op.op != _OP_PREPCALLK &&
                   op.op != _OP_MOVE && op.op != _OP_DMOVE) return false;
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
        sites[ip].prepare = prep; sites[ip].callee = is_self ? nullptr : callee_proto;
        sites[ip].callee_closure = is_self ? nullptr : callee; sites[ip].self_call = is_self;
        sites[ip].generator_foreach = is_gen_fe; sites[ip].fe_ip = gen_fe_ip; sites[ip].fe_exit_ip = gen_exit_ip;
        preparations[prep] = true;
    }
    if(bindings.empty() && param_closure.param < 0) return false;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip)
        if(p->_instructions[ip].op == _OP_PREPCALLK && !preparations[ip] && !factories[ip]) return false;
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
        if(sites[ip].generator_foreach) {
            SQInteger fe_ip = sites[ip].fe_ip;
            SQInteger exit_ip = sites[ip].fe_exit_ip;
            SQInteger jmp_ip = exit_ip - 1;
            const auto &fe = p->_instructions[fe_ip];
            SQInteger base = slots;
            SQInteger yidx = base + callee->_stacksize;
            slots = yidx + 1;
            if(slots > SQJitLeafPlan::MAX_SCALAR_SLOTS) return false;
            SQInteger literal_base = literals.size();
            if(literal_base + callee->_nliterals > 255) return false;
            literals.insert(literals.end(), callee->_literals, callee->_literals + callee->_nliterals);
            for(SQInteger n = 1; n < i._arg3; ++n)
                code.push_back(SQInstruction(_OP_MOVE, base + n, i._arg2 + n));
            code.push_back(SQInstruction(_OP_LOADINT, yidx, 0));
            std::vector<SQInteger> leaf_offsets(callee->_ninstructions);
            std::vector<Fixup> leaf_branches;
            std::vector<SQInteger> done_jumps;
            for(SQInteger at = 0; at < callee->_ninstructions; ++at) {
                leaf_offsets[at] = code.size();
                const auto &op = callee->_instructions[at];
                if(op.op == _OP_RETURN) {
                    done_jumps.push_back(code.size());
                    code.push_back(SQInstruction(_OP_JMP));
                } else if(op.op == _OP_YIELD) {
                    if(analysis.live_in[fe_ip + 2].test(fe._arg2))
                        code.push_back(SQInstruction(_OP_MOVE, fe._arg2, yidx));
                    if(analysis.live_in[fe_ip + 2].test(fe._arg2 + 1))
                        code.push_back(SQInstruction(_OP_MOVE, fe._arg2 + 1, base + op._arg1));
                    code.push_back(SQInstruction(_OP_INCL, 255, yidx, 0, 1));
                    SQInteger body_len = jmp_ip - (fe_ip + 2);
                    std::vector<SQInteger> body_offsets(body_len);
                    std::vector<Fixup> body_branches;
                    std::vector<SQInteger> cont_jumps;
                    for(SQInteger b = 0; b < body_len; ++b) {
                        SQInteger src_ip = fe_ip + 2 + b;
                        body_offsets[b] = code.size();
                        const auto &bi = p->_instructions[src_ip];
                        SQInteger t = analysis.facts[src_ip].target;
                        if(t >= 0) {
                            if(t == exit_ip) done_jumps.push_back(code.size());
                            else if(t == fe_ip) cont_jumps.push_back(code.size());
                            else body_branches.push_back({(SQInteger)code.size(), t - (fe_ip + 2)});
                        }
                        code.push_back(bi);
                    }
                    for(const auto &br : body_branches)
                        code[br.instruction]._arg1 = body_offsets[br.target] - br.instruction - 1;
                    for(SQInteger cj : cont_jumps)
                        code[cj]._arg1 = (SQInteger)code.size() - cj - 1;
                } else {
                    SQInteger target;
                    if(sq_bytecode_branch_target(op, at, target)) leaf_branches.push_back({(SQInteger)code.size(), target});
                    code.push_back(remap(op, base, literal_base));
                }
            }
            for(const auto &br : leaf_branches)
                code[br.instruction]._arg1 = leaf_offsets[br.target] - br.instruction - 1;
            for(SQInteger dj : done_jumps)
                code[dj]._arg1 = (SQInteger)code.size() - dj - 1;
            for(SQInteger skip = ip + 1; skip <= jmp_ip; ++skip) offsets[skip] = code.size();
            ip = jmp_ip;
            if(code.size() > 2048) return false;
            continue;
        }
        SQInteger base = slots;
        slots += callee->_stacksize;
        SQInteger result = (i.op == _OP_TAILCALL || i._arg0 == 255) ? slots++ : (SQInteger)i._arg0;
        if(slots > SQJitLeafPlan::MAX_SCALAR_SLOTS) return false;
        SQInteger literal_base = literals.size();
        if(literal_base + callee->_nliterals > 255) return false; // DLOAD's second index is one byte.
        literals.insert(literals.end(), callee->_literals, callee->_literals + callee->_nliterals);
        // Isolate every parameter from the caller: helpers may overwrite them.
        if(callee->_varparams) {
            SQInteger fixed = callee->_nparameters - 1;
            SQInteger nvargs = i._arg3 - fixed;
            for(SQInteger n = 1; n < fixed; ++n)
                code.push_back(SQInstruction(_OP_MOVE, base + n, i._arg2 + n));
            code.push_back(SQInstruction(_OP_NEWOBJ, base + fixed, nvargs, 0, NOT_ARRAY));
            for(SQInteger n = 0; n < nvargs; ++n)
                code.push_back(SQInstruction(_OP_APPENDARRAY, base + fixed, i._arg2 + fixed + n, AAT_STACK));
        } else {
            for(SQInteger n = 1; n < i._arg3; ++n)
                code.push_back(SQInstruction(_OP_MOVE, base + n, i._arg2 + n));
            SQInteger diff = callee->_nparameters - i._arg3;
            if(diff > 0) {
                SQInteger dstart = callee->_ndefaultparams - diff;
                for(SQInteger k = 0; k < diff; ++k) {
                    const SQObjectPtr &dv = sites[ip].callee_closure->_defaultparams[dstart + k];
                    SQInteger lit_idx = -1;
                    for(size_t li = 0; li < literals.size(); ++li) {
                        if(sq_type(literals[li]) == sq_type(dv) && _rawval(literals[li]) == _rawval(dv)) {
                            lit_idx = (SQInteger)li; break;
                        }
                    }
                    if(lit_idx < 0) {
                        if(literals.size() >= 255) return false;
                        lit_idx = (SQInteger)literals.size();
                        literals.push_back(dv);
                    }
                    code.push_back(SQInstruction(_OP_LOAD, base + i._arg3 + k, lit_idx));
                }
            }
        }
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
                auto mapped = remap(op, base, literal_base);
                // A root-table helper passes its own receiver to callbacks.
                // Its private argument window omits that managed operand.
                if(has_factory) {
                    if((op.op == _OP_MOVE || op.op == _OP_DMOVE) && op._arg1 == 0) mapped._arg1 = 0;
                    if(op.op == _OP_DMOVE && op._arg3 == 0) mapped._arg3 = 0;
                }
                code.push_back(mapped);
            }
        }
        for(const auto &branch : leaf_branches)
            code[branch.instruction]._arg1 = leaf_offsets[branch.target] - branch.instruction - 1;
        for(SQInteger at : returns) code[at]._arg1 = code.size() - at - 1;
        if(i.op == _OP_TAILCALL) code.push_back(SQInstruction(_OP_RETURN, 1, result));
        if(code.size() > 2048) return false;
    }
    for(const auto &branch : branches)
        code[branch.instruction]._arg1 = offsets[branch.target] - branch.instruction - 1;
    if(code.empty() || code.size() > 2048) return false;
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

// Only pure scalar frames may defer publishing a caught error until return.
// A prior managed error can run a release hook at the throw site.
SQInteger sqjit_can_defer_caught_error(SQSharedState *ss)
{
    if(!ss || ss->_notifyallexceptions) return 0;
    auto &ctx = sqjit_context(ss);
    auto *vm = ctx.active_vm;
    return vm && !vm->_debughook && !ctx.active_logs && !ISREFCOUNTED(sq_type(vm->_lasterror));
}

// Track the handler stack at every reachable instruction after inlining.
// Incompatible stacks at a join or an escaping throw require the interpreter.
bool sqjit_lower_static_traps(SQFunctionProto *p, std::vector<SQInteger> &temporary_writes,
                        SQObjectPtr &out_proto, bool &has_throws) {
    has_throws = false;
    if(!p || p->_ninstructions <= 0 || p->_ninstructions > 4096) return false;
    bool has_trap_op = false;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        auto op = p->_instructions[ip].op;
        if(op == _OP_POSTFOREACH || op == _OP_CLOSURE || op == _OP_CLOSE || op == SQJIT_OP_SELF_CALL) return false;
        if(op == _OP_PUSHTRAP || op == _OP_POPTRAP || op == _OP_THROW) has_trap_op = true;
    }
    if(!has_trap_op || p->_bgenerator) return false;
    SQBytecodeAnalysis analysis;
    if(!analysis.Build(p->_instructions, p->_ninstructions, p->_stacksize)) return false;
    using Trap = std::pair<SQInteger, SQInteger>; // (catch_reg, handler_ip)
    using Stack = std::vector<Trap>;
    std::vector<Stack> stacks(p->_ninstructions);
    std::vector<bool> visited(p->_ninstructions, false);
    std::vector<SQInteger> worklist;
    visited[0] = true;
    worklist.push_back(0);
    auto visit_edge = [&](SQInteger dest, const Stack &st) -> bool {
        if(dest < 0 || dest >= p->_ninstructions) return false;
        if(!visited[dest]) {
            visited[dest] = true;
            stacks[dest] = st;
            worklist.push_back(dest);
            return true;
        }
        return stacks[dest] == st;
    };
    while(!worklist.empty()) {
        SQInteger ip = worklist.back(); worklist.pop_back();
        const auto &i = p->_instructions[ip];
        const auto &f = analysis.facts[ip];
        Stack st = stacks[ip];
        if(i.op == _OP_PUSHTRAP) {
            if(f.target < 0 || f.target >= p->_ninstructions || st.size() >= 16) return false;
            st.push_back({i._arg0, f.target});
            if(!visit_edge(ip + 1, st)) return false;
        } else if(i.op == _OP_POPTRAP) {
            if(i._arg0 < 0 || st.size() < (size_t)i._arg0) return false;
            st.resize(st.size() - (size_t)i._arg0);
            if(!visit_edge(ip + 1, st)) return false;
        } else if(i.op == _OP_THROW) {
            if(st.empty()) return false;
            has_throws = true;
            SQInteger handler = st.back().second;
            st.pop_back();
            if(!visit_edge(handler, st)) return false;
        } else {
            if(f.fallthrough && !visit_edge(ip + 1, st)) return false;
            if(f.target >= 0 && !visit_edge(f.target, st)) return false;
        }
    }
    std::vector<SQInstruction> code;
    std::vector<SQInteger> offsets(p->_ninstructions);
    struct Fixup { SQInteger at, target; };
    std::vector<Fixup> branches;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        offsets[ip] = (SQInteger)code.size();
        const auto &i = p->_instructions[ip];
        if(!visited[ip] || i.op == _OP_PUSHTRAP || i.op == _OP_POPTRAP) {
            code.push_back(SQInstruction(_OP_LINE));
            continue;
        }
        if(i.op == _OP_THROW) {
            const auto &top = stacks[ip].back();
            // The last caught value is observable via sq_getlasterror even
            // when the script never reads its catch variable.
            code.emplace_back(SQJIT_OP_CAUGHT, i._arg0);
            if(analysis.live_in[top.second].test(top.first))
                code.push_back(SQInstruction(_OP_MOVE, top.first, i._arg0));
            branches.push_back({(SQInteger)code.size(), top.second});
            code.push_back(SQInstruction(_OP_JMP));
            continue;
        }
        if(analysis.facts[ip].target >= 0) branches.push_back({(SQInteger)code.size(), analysis.facts[ip].target});
        code.push_back(i);
    }
    for(const auto &br : branches) code[br.at]._arg1 = offsets[br.target] - br.at - 1;
    std::vector<SQInteger> touches;
    for(auto ip : temporary_writes) {
        if(ip < 0 || ip >= p->_ninstructions) return false;
        touches.push_back(offsets[ip]);
    }
    auto result = SQFunctionProto::Create(p->_sharedstate, code.size(), p->_nliterals, p->_nparameters,
        0, p->_noutervalues, 0, 0, 0);
    if(!result) return false;
    result->_stacksize = p->_stacksize; result->_bgenerator = false; result->_varparams = 0;
    result->_name = p->_name; result->_sourcename = p->_sourcename;
    std::copy(code.begin(), code.end(), result->_instructions);
    std::copy(p->_literals, p->_literals + p->_nliterals, result->_literals);
    out_proto = SQObjectPtr(result);
    temporary_writes = std::move(touches);
    return true;
}
