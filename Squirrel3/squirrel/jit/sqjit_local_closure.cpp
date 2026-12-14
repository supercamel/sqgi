// Scalar replacement for local closures and their private captured cells.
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
#include <cstdint>

static bool local_closure_body_supported(SQFunctionProto *p, bool private_arrays = false) {
    if(!p || p->_bgenerator || p->_varparams || p->_ndefaultparams ||
       p->_ninstructions <= 0 || p->_ninstructions > 128 || p->_stacksize <= 0 ||
       p->_stacksize > SQJitLeafPlan::MAX_SCALAR_SLOTS) return false;
    for(SQInteger oi = 0; oi < p->_noutervalues; ++oi) {
        if(p->_outervalues[oi]._type != otLOCAL || sq_type(p->_outervalues[oi]._src) != OT_INTEGER) return false;
    }
    SQBytecodeAnalysis a;
    if(!a.Build(p->_instructions, p->_ninstructions, p->_stacksize)) return false;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        const auto &i = p->_instructions[ip];
        if(a.facts[ip].target >= p->_ninstructions || a.facts[ip].reads.test(0) || a.facts[ip].writes.test(0))
            return false;
        switch(i.op) {
        case _OP_LINE: case _OP_LOAD: case _OP_DLOAD: case _OP_LOADINT: case _OP_LOADFLOAT:
        case _OP_LOADBOOL: case _OP_LOADNULLS: case _OP_MOVE: case _OP_DMOVE:
        case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD: case _OP_NEG:
        case _OP_BITW: case _OP_BWNOT: case _OP_NOT: case _OP_AND: case _OP_OR:
        case _OP_EQ: case _OP_NE: case _OP_CMP: case _OP_JCMP: case _OP_JZ: case _OP_JMP:
        case _OP_RETURN: case _OP_INCL: case _OP_PINCL:
        case _OP_GETOUTER: case _OP_SETOUTER:
            break;
        case _OP_NEWOBJ:
            if(!private_arrays || i._arg3 != NOT_ARRAY) return false;
            break;
        case _OP_APPENDARRAY:
            if(!private_arrays || (i._arg2 != AAT_STACK && i._arg2 != AAT_INT)) return false;
            break;
        case _OP_EXISTS: case _OP_GET: case _OP_CLONE:
            if(!private_arrays) return false;
            break;
        default: return false;
        }
        if((i.op == _OP_GETOUTER || i.op == _OP_SETOUTER) && (i._arg1 < 0 || i._arg1 >= p->_noutervalues)) return false;
        if((i.op == _OP_LOAD || i.op == _OP_DLOAD || ((i.op == _OP_EQ || i.op == _OP_NE) && i._arg3)) &&
           (i._arg1 < 0 || i._arg1 >= p->_nliterals)) return false;
        if(i.op == _OP_DLOAD && (i._arg3 < 0 || i._arg3 >= p->_nliterals)) return false;
    }
    return true;
}
static bool closure_factory_supported(SQFunctionProto *p) {
    if(!p || p->_bgenerator || p->_varparams || p->_ndefaultparams || p->_noutervalues ||
       p->_ninstructions <= 0 || p->_ninstructions > 64 || p->_stacksize <= 0 ||
       p->_stacksize > SQJitLeafPlan::MAX_SCALAR_SLOTS) return false;
    bool has_closure = false;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        const auto &i = p->_instructions[ip];
        // Full liveness includes all captures at dynamic instructions. Only
        // inspect explicit operands here and check the actual capture slots
        // when assigning private cells below.
        const auto facts = sq_bytecode_facts(i, ip, p->_stacksize);
        if(!facts.valid || (facts.reads.test(0) && i.op != _OP_CLOSURE) || facts.writes.test(0) || facts.target >= p->_ninstructions ||
            (facts.target >= 0 && facts.target <= ip)) return false;
        if((i.op == _OP_LOAD || i.op == _OP_DLOAD || ((i.op == _OP_EQ || i.op == _OP_NE) && i._arg3)) &&
            (i._arg1 < 0 || i._arg1 >= p->_nliterals)) return false;
        if(i.op == _OP_DLOAD && i._arg3 >= p->_nliterals) return false;
        switch(i.op) {
        case _OP_LINE: case _OP_LOAD: case _OP_DLOAD: case _OP_LOADINT: case _OP_LOADFLOAT:
        case _OP_LOADBOOL: case _OP_LOADNULLS: case _OP_MOVE: case _OP_DMOVE:
        case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD: case _OP_NEG:
        case _OP_BITW: case _OP_BWNOT: case _OP_NOT: case _OP_AND: case _OP_OR:
        case _OP_EQ: case _OP_NE: case _OP_CMP: case _OP_JCMP: case _OP_JZ: case _OP_JMP:
        case _OP_RETURN: case _OP_INCL: case _OP_PINCL:
            break;
        case _OP_CLOSURE: {
            if(i._arg2 != 255 || i._arg1 < 0 || i._arg1 >= p->_nfunctions ||
               sq_type(p->_functions[i._arg1]) != OT_FUNCPROTO) return false;
            if(!local_closure_body_supported(_funcproto(p->_functions[i._arg1]))) return false;
            has_closure = true;
            break;
        }
        default: return false;
        }
    }
    return has_closure;
}
#include "sqjit_closure_array.inc"

bool sqjit_lower_local_closures(SQFunctionProto *p, SQObjectPtr *entry, SQClosure *closure,
                          std::vector<SQJitScalarBinding> &out_bindings,
                          std::vector<SQInteger> &temporary_writes, SQObjectPtr &out_proto, bool indexed_cells, bool private_arrays) {
    if(!p || !entry || !closure || closure->_env || sq_type(entry[0]) != OT_TABLE ||
       p->_bgenerator || p->_varparams || p->_ndefaultparams || p->_noutervalues ||
       p->_ninstructions <= 0 || p->_ninstructions > 512 || p->_stacksize <= 0 ||
       p->_stacksize > SQJitLeafPlan::MAX_SCALAR_SLOTS) return false;
    bool has_direct_closure = false, has_factory_call = false, has_foreach = false;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        const auto &i = p->_instructions[ip];
        if(i.op == _OP_CLOSURE) {
            // Binding an explicit receiver can throw at creation, even if
            // the callback never reads this or is never invoked.
            if(i._arg2 != 255) return false;
            has_direct_closure = true;
        }
        if(i.op == _OP_FOREACH) has_foreach = true;
        if(i.op == _OP_PREPCALLK && i._arg2 == 0 && i._arg1 >= 0 && i._arg1 < p->_nliterals &&
           sq_type(p->_literals[i._arg1]) == OT_STRING) {
            SQObjectPtr val;
            if(_table(entry[0])->GetRaw(p->_literals[i._arg1], val) && sq_type(val) == OT_CLOSURE &&
               !_closure(val)->_env && closure_factory_supported(_closure(val)->_function))
                has_factory_call = true;
        }
    }
    if(!has_direct_closure && !has_factory_call) return false;
    if(private_arrays && (has_factory_call || has_foreach)) return false;
    const bool closure_array = indexed_cells && has_foreach && has_direct_closure &&
                               !has_factory_call && temporary_writes.empty();
    SQBytecodeAnalysis analysis;
    if(!analysis.Build(p->_instructions, p->_ninstructions, p->_stacksize)) return false;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        const auto &f = analysis.facts[ip];
        if(f.target >= p->_ninstructions || f.writes.test(0)) return false;
        // A closed lexical block can reuse the source slot while the old
        // cell remains reachable. A single scalar slot cannot represent both.
        if(p->_instructions[ip].op == _OP_CLOSE || (!closure_array && !private_arrays && p->_instructions[ip].op == _OP_SET)) return false;
    }
    std::vector<LocalClosureDesc> descs;
    std::vector<SQInstruction> code;
    std::vector<SQObjectPtr> literals(p->_literals, p->_literals + p->_nliterals);
    auto add_lit = [&](const SQObjectPtr &v) -> SQInteger {
        for(size_t n = 0; n < literals.size(); ++n)
            if(sq_type(literals[n]) == sq_type(v) && _rawval(literals[n]) == _rawval(v)) return (SQInteger)n;
        literals.push_back(v);
        return (SQInteger)literals.size() - 1;
    };
    // Identify factory calls in p.
    std::vector<SQClosure *> factory_at(p->_ninstructions, nullptr);
    std::vector<SQInteger> factory_prep(p->_ninstructions, -1);
    std::vector<bool> is_factory_prep(p->_ninstructions, false);
    std::vector<SQJitScalarBinding> new_bindings;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        const auto &i = p->_instructions[ip];
        if(i.op != _OP_CALL || i._arg0 == 255) continue;
        SQInteger prep = ip - 1;
        while(prep >= 0) {
            if(analysis.leaders[prep + 1]) { prep = -1; break; }
            if(analysis.facts[prep].writes.test(i._arg1)) break;
            if(analysis.facts[prep].writes.test(i._arg2)) { prep = -1; break; }
            --prep;
        }
        if(prep < 0 || is_factory_prep[prep]) continue;
        const auto &pi = p->_instructions[prep];
        if(pi.op != _OP_PREPCALLK || pi._arg2 != 0 || pi._arg0 != i._arg1 || pi._arg3 != i._arg2 ||
           pi._arg0 == pi._arg3 || pi._arg1 < 0 || pi._arg1 >= p->_nliterals) continue;
        const auto &key = p->_literals[pi._arg1];
        SQObjectPtr val;
        if(sq_type(key) != OT_STRING || !_table(entry[0])->GetRaw(key, val) || sq_type(val) != OT_CLOSURE) continue;
        SQClosure *fc = _closure(val);
        if(fc->_env || fc->_function->_nparameters != i._arg3 || !closure_factory_supported(fc->_function)) continue;
        // Erasing PREPCALLK is legal only when this call consumes both
        // managed operands and no intervening expression can observe them.
        for(SQInteger slot : {(SQInteger)pi._arg0,(SQInteger)pi._arg3}) {
            for(SQInteger at = prep+1; at < ip; ++at)
                if(analysis.facts[at].reads.test(slot)) return false;
            if(slot != i._arg0 && analysis.live_in[ip+1].test(slot)) return false;
        }
        // Require factory call is not inside a loop (no backward branch spans across ip).
        bool in_loop = false;
        for(SQInteger k = 0; k < p->_ninstructions; ++k) {
            SQInteger t = analysis.facts[k].target;
            if(t >= 0 && t <= ip && k >= ip) { in_loop = true; break; }
        }
        if(in_loop) return false;
        factory_at[ip] = fc;
        factory_prep[ip] = prep;
        is_factory_prep[prep] = true;
        SQJitScalarBinding b; b.key = key; b.target = SQObjectPtr(fc->GetWeakRef(OT_CLOSURE));
        bool dup = false;
        for(const auto &ex : new_bindings) if(sq_type(ex.key) == sq_type(key) && _rawval(ex.key) == _rawval(key)) dup = true;
        if(!dup) new_bindings.push_back(b);
    }
    // Phase 1+2: Lower factory calls and direct _OP_CLOSUREs into integer closure tags (10000 + cid).
    SQInteger slots = p->_stacksize;
    std::vector<SQInteger> offsets(p->_ninstructions);
    struct Fixup { SQInteger at, target; };
    std::vector<Fixup> branches;
    auto remap_op = [&](SQInstruction op, SQInteger base, const std::vector<SQInteger> &lm,
                        const std::vector<SQInteger> *captures) -> SQInstruction {
        switch(op.op) {
        case _OP_LINE: case _OP_JMP: break;
        case _OP_LOAD: op._arg0 += base; op._arg1 = lm[op._arg1]; break;
        case _OP_DLOAD: op._arg0 += base; op._arg2 += base; op._arg1 = lm[op._arg1]; op._arg3 = lm[op._arg3]; break;
        case _OP_LOADINT: case _OP_LOADBOOL: case _OP_LOADFLOAT: case _OP_LOADNULLS: op._arg0 += base; break;
        case _OP_MOVE: case _OP_NEG: case _OP_BWNOT: case _OP_NOT: op._arg0 += base; op._arg1 += base; break;
        case _OP_DMOVE: op._arg0 += base; op._arg1 += base; op._arg2 += base; op._arg3 += base; break;
        case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD: case _OP_BITW: case _OP_CMP:
            op._arg0 += base; op._arg1 += base; op._arg2 += base; break;
        case _OP_INCL: case _OP_PINCL: if(op._arg0 != 255) op._arg0 += base; op._arg1 += base; break;
        case _OP_EQ: case _OP_NE: op._arg0 += base; op._arg2 += base; op._arg1 = op._arg3 ? lm[op._arg1] : op._arg1 + base; break;
        case _OP_JZ: op._arg0 += base; break;
        case _OP_JCMP: case _OP_AND: case _OP_OR: op._arg0 += base; op._arg2 += base; break;
        case _OP_NEWOBJ: op._arg0 += base; break;
        case _OP_APPENDARRAY:
            op._arg0 += base;
            if(op._arg2 == AAT_STACK) op._arg1 += base;
            break;
        case _OP_GET: case _OP_EXISTS:
            op._arg0 += base; op._arg1 += base; op._arg2 += base; break;
        case _OP_CLONE: op._arg0 += base; op._arg1 += base; break;
        case _OP_GETOUTER: op = SQInstruction(_OP_MOVE, op._arg0 + base, (*captures)[op._arg1]); break;
        default: break;
        }
        return op;
    };
    if(closure_array && !lower_closure_array(p, descs, code, slots, add_lit, remap_op)) return false;
    for(SQInteger ip = 0; !closure_array && ip < p->_ninstructions; ++ip) {
        offsets[ip] = (SQInteger)code.size();
        const auto &i = p->_instructions[ip];
        if(is_factory_prep[ip]) { code.push_back(SQInstruction(_OP_LINE)); continue; }
        if(i.op == _OP_CLOSURE) {
            for(SQInteger k = 0; k < p->_ninstructions; ++k) {
                SQInteger t = analysis.facts[k].target;
                if(t >= 0 && t <= ip && k >= ip) return false;
            }
            if(i._arg1 < 0 || i._arg1 >= p->_nfunctions || sq_type(p->_functions[i._arg1]) != OT_FUNCPROTO) return false;
            SQFunctionProto *cp = _funcproto(p->_functions[i._arg1]);
            if(!local_closure_body_supported(cp, private_arrays) || descs.size() >= 16) return false;
            LocalClosureDesc d; d.proto = cp; d.tag_ip = (SQInteger)code.size();
            for(SQInteger oi = 0; oi < cp->_noutervalues; ++oi) {
                SQInteger slot = _integer(cp->_outervalues[oi]._src);
                if(slot <= 0 || slot >= p->_stacksize) return false;
                d.capture_slots.push_back(slot);
            }
            SQInteger cid = (SQInteger)descs.size();
            descs.push_back(std::move(d));
            code.push_back(SQInstruction(_OP_LOADINT, i._arg0, 10000 + cid));
            continue;
        }
        if(factory_at[ip]) {
            SQFunctionProto *fp = factory_at[ip]->_function;
            SQInteger base = slots;
            slots += fp->_stacksize;
            if(slots > SQJitLeafPlan::MAX_SCALAR_SLOTS) return false;
            std::vector<SQInteger> lm(fp->_nliterals);
            for(SQInteger n = 0; n < fp->_nliterals; ++n) lm[n] = add_lit(fp->_literals[n]);
            for(SQInteger n = 1; n < i._arg3; ++n) code.push_back(SQInstruction(_OP_MOVE, base + n, i._arg2 + n));
            std::vector<SQInteger> fo(fp->_ninstructions);
            std::vector<Fixup> fb;
            std::vector<SQInteger> rets;
            for(SQInteger at = 0; at < fp->_ninstructions; ++at) {
                fo[at] = (SQInteger)code.size();
                const auto &op = fp->_instructions[at];
                if(op.op == _OP_CLOSURE) {
                    SQFunctionProto *cp = _funcproto(fp->_functions[op._arg1]);
                    if(descs.size() >= 16) return false;
                    LocalClosureDesc d; d.proto = cp; d.tag_ip = (SQInteger)code.size();
                    for(SQInteger oi = 0; oi < cp->_noutervalues; ++oi) {
                        SQInteger slot = _integer(cp->_outervalues[oi]._src);
                        if(slot <= 0 || slot >= fp->_stacksize) return false;
                        d.capture_slots.push_back(base + slot);
                    }
                    SQInteger cid = (SQInteger)descs.size();
                    descs.push_back(std::move(d));
                    code.push_back(SQInstruction(_OP_LOADINT, base + op._arg0, 10000 + cid));
                    continue;
                }
                if(op.op == _OP_RETURN) {
                    if(op._arg0 == 255) {
                        bool targeted = false;
                        for(SQInteger k = 0; k < fp->_ninstructions; ++k) {
                            SQInteger t;
                            if(sq_bytecode_branch_target(fp->_instructions[k], k, t) && t == at) { targeted = true; break; }
                        }
                        if(at > 0 && fp->_instructions[at - 1].op == _OP_RETURN && !targeted) {
                            code.push_back(SQInstruction(_OP_LINE));
                            continue;
                        }
                        return false;
                    }
                    code.push_back(SQInstruction(_OP_MOVE, i._arg0, base + op._arg1));
                    rets.push_back((SQInteger)code.size());
                    code.push_back(SQInstruction(_OP_JMP));
                    continue;
                }
                if(op.op == _OP_DLOAD && lm[op._arg3] > 255) return false;
                SQInteger t;
                if(sq_bytecode_branch_target(op, at, t)) fb.push_back({(SQInteger)code.size(), t});
                code.push_back(remap_op(op, base, lm, nullptr));
            }
            for(const auto &br : fb) code[br.at]._arg1 = fo[br.target] - br.at - 1;
            for(SQInteger r : rets) {
                bool only_lines = true;
                for(SQInteger k = r + 1; k < (SQInteger)code.size(); ++k)
                    if(code[k].op != _OP_LINE) { only_lines = false; break; }
                if(only_lines) code[r] = SQInstruction(_OP_LINE);
                else code[r]._arg1 = (SQInteger)code.size() - r - 1;
            }
            continue;
        }
        if(analysis.facts[ip].target >= 0) branches.push_back({(SQInteger)code.size(), analysis.facts[ip].target});
        code.push_back(i);
    }
    if(descs.empty()) return false;
    for(const auto &br : branches) code[br.at]._arg1 = offsets[br.target] - br.at - 1;
    // Phase 3: Infer closure-tag bitmasks across registers & local arrays.
    SQBytecodeAnalysis a2;
    if(!a2.Build(code.data(), (SQInteger)code.size(), slots)) return false;
    SQInteger nins = (SQInteger)code.size();
    std::vector<SQInteger> tag_cid(nins, -1), arr_id(nins, -1);
    SQInteger num_arrs = 0;
    for(size_t cid = 0; cid < descs.size(); ++cid) tag_cid[descs[cid].tag_ip] = (SQInteger)cid;
    for(SQInteger ip = 0; ip < nins; ++ip) {
        // In a private data graph every array is ordinary data. Keeping
        // its mask plain rejects all stores of a closure tag into an array.
        if(!private_arrays && code[ip].op == _OP_NEWOBJ && code[ip]._arg3 == NOT_ARRAY) {
            if(num_arrs >= 16) return false;
            arr_id[ip] = num_arrs++;
        }
    }
    std::vector<std::vector<uint32_t>> cmask(nins), amask(nins);
    std::vector<uint32_t> arr_elem_cmask(num_arrs, 0);
    // A single possible closure does not prove callability when a different
    // predecessor or array element can supply an ordinary value.
    constexpr uint32_t plain = UINT32_C(1) << 31;
    cmask[0].assign(slots, plain); amask[0].assign(slots, plain);
    bool changed = true;
    for(unsigned visits = 0; changed && visits < 256; ++visits) {
        changed = false;
        for(SQInteger ip = 0; ip < nins; ++ip) {
            if(cmask[ip].empty()) continue;
            const auto &i = code[ip];
            auto oc = cmask[ip], oa = amask[ip];
            for(SQInteger r = 0; r < slots; ++r) if(a2.facts[ip].writes.test(r)) {
                if(a2.facts[ip].kills.test(r)) { oc[r] = plain; oa[r] = plain; }
                else { oc[r] |= plain; oa[r] |= plain; }
            }
            if(tag_cid[ip] >= 0) oc[i._arg0] = 1u << tag_cid[ip];
            else if(arr_id[ip] >= 0) oa[i._arg0] = 1u << arr_id[ip];
            else if(i.op == _OP_MOVE || i.op == _OP_DMOVE) {
                oc[i._arg0] = cmask[ip][i._arg1]; oa[i._arg0] = amask[ip][i._arg1];
                if(i.op == _OP_DMOVE) {
                    oc[i._arg2] = (i._arg3 == i._arg0) ? oc[i._arg0] : cmask[ip][i._arg3];
                    oa[i._arg2] = (i._arg3 == i._arg0) ? oa[i._arg0] : amask[ip][i._arg3];
                }
            } else if(i.op == _OP_APPENDARRAY) {
                const uint32_t element = i._arg2 == AAT_STACK ? cmask[ip][i._arg1] : plain;
                for(SQInteger a = 0; a < num_arrs; ++a) if(amask[ip][i._arg0] & (1u << a)) {
                    uint32_t nv = arr_elem_cmask[a] | element;
                    if(nv != arr_elem_cmask[a]) { arr_elem_cmask[a] = nv; changed = true; }
                }
            } else if(i.op == _OP_GET || i.op == _OP_GETK || i.op == _OP_PREPCALL) {
                SQInteger recv = (i.op == _OP_GET) ? i._arg1 : i._arg2;
                uint32_t v = amask[ip][recv] & plain;
                for(SQInteger a = 0; a < num_arrs; ++a) if(amask[ip][recv] & (1u << a)) v |= arr_elem_cmask[a];
                oc[i._arg0] = v;
                if(i.op == _OP_PREPCALL) oa[i._arg3] = amask[ip][recv];
            }
            auto mrg = [&](SQInteger dest) {
                if(dest < 0 || dest >= nins) return;
                if(cmask[dest].empty()) { cmask[dest] = oc; amask[dest] = oa; changed = true; return; }
                for(SQInteger r = 0; r < slots; ++r) {
                    uint32_t nc = cmask[dest][r] | oc[r], na = amask[dest][r] | oa[r];
                    if(nc != cmask[dest][r] || na != amask[dest][r]) { cmask[dest][r] = nc; amask[dest][r] = na; changed = true; }
                }
            };
            if(a2.facts[ip].fallthrough) mrg(ip + 1);
            if(a2.facts[ip].target >= 0) mrg(a2.facts[ip].target);
        }
    }
    if(changed) return false;
    // Validate no closure tag escapes into return/arithmetic and collect closure call sites.
    std::vector<SQInstruction> prep_repl(nins, SQInstruction(_OP_LINE));
    std::vector<bool> is_this_prep(nins, false);
    bool any_closure_call = false;
    for(SQInteger ip = 0; ip < nins; ++ip) {
        if(cmask[ip].empty()) continue;
        const auto &i = code[ip];
        if(i.op == _OP_CALL || i.op == _OP_TAILCALL) {
            uint32_t m = cmask[ip][i._arg1];
            if(!m || (m & plain)) return false;
            for(SQInteger r = i._arg2 + 1; r < i._arg2 + i._arg3; ++r)
                if((cmask[ip][r] | amask[ip][r]) & ~plain) return false;
            for(const auto &d : descs) for(SQInteger r : d.capture_slots)
                if((cmask[ip][r] | amask[ip][r]) & ~plain) return false;
            for(size_t cid = 0; cid < descs.size(); ++cid)
                if((m & (1u << cid)) && descs[cid].proto->_nparameters != i._arg3) return false;
            // Find the MOVE/DMOVE/LOADNULLS that populated i._arg2 (this = root).
            SQInteger rprep = ip - 1;
            while(rprep >= 0) {
                if(a2.leaders[rprep + 1]) return false;
                if(a2.facts[rprep].writes.test(i._arg2)) break;
                --rprep;
            }
            if(rprep < 0 || is_this_prep[rprep]) return false;
            for(SQInteger at = rprep+1; at < ip; ++at)
                if(a2.facts[at].reads.test(i._arg2)) return false;
            if(i.op != _OP_TAILCALL && i._arg2 != i._arg0 && a2.live_in[ip+1].test(i._arg2)) return false;
            const auto &rp = code[rprep];
            auto receiver = [&](SQInteger r) { return r == 0 || !(amask[rprep][r] & plain); };
            if((rp.op == _OP_MOVE && rp._arg0 == i._arg2 && receiver(rp._arg1)) ||
               (rp.op == _OP_LOADNULLS && rp._arg0 == i._arg2 && rp._arg1 == 1)) {
                prep_repl[rprep] = SQInstruction(_OP_LINE);
            } else if(rp.op == _OP_DMOVE && rp._arg0 == i._arg2 && receiver(rp._arg1) && rp._arg2 != rp._arg0 && rp._arg3 != rp._arg0) {
                prep_repl[rprep] = SQInstruction(_OP_MOVE, rp._arg2, rp._arg3);
            } else if(rp.op == _OP_DMOVE && rp._arg2 == i._arg2 && receiver(rp._arg3) && rp._arg0 != rp._arg2 && rp._arg3 != rp._arg0) {
                prep_repl[rprep] = SQInstruction(_OP_MOVE, rp._arg0, rp._arg1);
            } else if(rp.op == _OP_PREPCALL && rp._arg0 == i._arg1 && rp._arg3 == i._arg2 && !(amask[rprep][rp._arg2] & plain)) {
                prep_repl[rprep] = SQInstruction(_OP_GET, rp._arg0, rp._arg2, rp._arg1);
            } else return false;
            is_this_prep[rprep] = true;
            any_closure_call = true;
            continue;
        }
        // Check closure tags are not read by forbidden ops.
        for(SQInteger r = 0; r < slots; ++r) {
            if(!a2.facts[ip].reads.test(r) || i.op == _OP_MOVE || i.op == _OP_DMOVE) continue;
            if((cmask[ip][r] & ~plain) && !(i.op == _OP_APPENDARRAY && i._arg2 == AAT_STACK &&
                i._arg1 == r && !(amask[ip][i._arg0] & plain))) return false;
            // Array element masks only describe direct, immutable lists. Do
            // not let another container hide a closure tag from this proof.
            if((amask[ip][r] & ~plain) && !(i.op == _OP_APPENDARRAY && i._arg0 == r) &&
                !(i.op == _OP_GET && i._arg1 == r) &&
                !((i.op == _OP_GETK || i.op == _OP_PREPCALL) && i._arg2 == r)) return false;
        }
    }
    if(!any_closure_call) return false;
    // Phase 4: Inline all closure calls (single-arm direct or multi-arm dispatch on tag).
    std::vector<SQInstruction> out_code;
    std::vector<SQInteger> out_off(nins);
    std::vector<Fixup> out_br;
    SQInteger final_slots = slots;
    for(SQInteger ip = 0; ip < nins; ++ip) {
        out_off[ip] = (SQInteger)out_code.size();
        const auto &i = code[ip];
        if(is_this_prep[ip]) { out_code.push_back(prep_repl[ip]); continue; }
        if(i.op != _OP_CALL && i.op != _OP_TAILCALL) {
            if(a2.facts[ip].target >= 0) out_br.push_back({(SQInteger)out_code.size(), a2.facts[ip].target});
            out_code.push_back(i);
            continue;
        }
        if(cmask[ip].empty()) return false;
        uint32_t m = cmask[ip][i._arg1];
        std::vector<SQInteger> cids;
        for(size_t cid = 0; cid < descs.size(); ++cid) if(m & (1u << cid)) cids.push_back((SQInteger)cid);
        SQSlotSet busy = a2.live_in[ip] | a2.facts[ip].reads | a2.facts[ip].writes;
        for(const auto &d : descs) for(auto cap : d.capture_slots) busy.set(cap);
        SQInteger max_stack = 0;
        for(auto cid : cids) max_stack = std::max<SQInteger>(max_stack, descs[cid].proto->_stacksize);
        SQInteger extent = max_stack + 2; // +tmp_tag, +cmp_reg
        SQInteger base = p->_nparameters;
        for(;; ++base) {
            if(base + extent > SQJitLeafPlan::MAX_SCALAR_SLOTS) return false;
            bool avail = true;
            for(SQInteger k = 0; k < extent; ++k) if(busy.test(base + k)) { avail = false; break; }
            if(avail) break;
        }
        final_slots = std::max<SQInteger>(final_slots, base + extent);
        SQInteger tmp_tag = base + max_stack, cmp_reg = tmp_tag + 1;
        SQInteger res_reg = (i.op == _OP_TAILCALL) ? tmp_tag : (SQInteger)i._arg0;
        std::vector<SQInteger> done_jumps;
        for(size_t ai = 0; ai < cids.size(); ++ai) {
            SQInteger cid = cids[ai];
            const auto &d = descs[cid];
            SQInteger jz_at = -1;
            if(ai + 1 < cids.size()) {
                out_code.push_back(SQInstruction(_OP_LOADINT, tmp_tag, 10000 + cid));
                out_code.push_back(SQInstruction(_OP_EQ, cmp_reg, tmp_tag, i._arg1, 0));
                jz_at = (SQInteger)out_code.size();
                out_code.push_back(SQInstruction(_OP_JZ, cmp_reg, 0));
            }
            for(SQInteger n = 1; n < i._arg3; ++n) out_code.push_back(SQInstruction(_OP_MOVE, base + n, i._arg2 + n));
            std::vector<SQInteger> lm(d.proto->_nliterals);
            for(SQInteger n = 0; n < d.proto->_nliterals; ++n) lm[n] = add_lit(d.proto->_literals[n]);
            std::vector<SQInteger> bo(d.proto->_ninstructions);
            std::vector<Fixup> bb;
            for(SQInteger at = 0; at < d.proto->_ninstructions; ++at) {
                bo[at] = (SQInteger)out_code.size();
                const auto &op = d.proto->_instructions[at];
                if(op.op == _OP_RETURN) {
                    if(op._arg0 == 255) {
                        bool targeted = false;
                        for(SQInteger k = 0; k < d.proto->_ninstructions; ++k) {
                            SQInteger t;
                            if(sq_bytecode_branch_target(d.proto->_instructions[k], k, t) && t == at) { targeted = true; break; }
                        }
                        if(at > 0 && d.proto->_instructions[at - 1].op == _OP_RETURN && !targeted) {
                            out_code.push_back(SQInstruction(_OP_LINE));
                            continue;
                        }
                        if(res_reg != 255) return false;
                    } else if(res_reg != 255) {
                        out_code.push_back(SQInstruction(_OP_MOVE, res_reg, base + op._arg1));
                    }
                    done_jumps.push_back((SQInteger)out_code.size());
                    out_code.push_back(SQInstruction(_OP_JMP));
                    continue;
                }
                if(op.op == _OP_SETOUTER) {
                    out_code.push_back(SQInstruction(_OP_MOVE, d.capture_slots[op._arg1], base + op._arg2));
                    if(op._arg0 != 255) out_code.push_back(SQInstruction(_OP_MOVE, base + op._arg0, base + op._arg2));
                    continue;
                }
                if(op.op == _OP_DLOAD && lm[op._arg3] > 255) return false;
                SQInteger t;
                if(sq_bytecode_branch_target(op, at, t)) bb.push_back({(SQInteger)out_code.size(), t});
                out_code.push_back(remap_op(op, base, lm, &d.capture_slots));
            }
            for(const auto &br : bb) out_code[br.at]._arg1 = bo[br.target] - br.at - 1;
            if(jz_at >= 0) out_code[jz_at]._arg1 = (SQInteger)out_code.size() - jz_at - 1;
        }
        for(SQInteger dj : done_jumps) {
            out_code[dj]._arg1 = (SQInteger)out_code.size() - dj - 1;
            if(out_code[dj]._arg1 == 0) out_code[dj] = SQInstruction(_OP_LINE);
        }
        if(i.op == _OP_TAILCALL) out_code.push_back(SQInstruction(_OP_RETURN, 1, res_reg));
        if(out_code.size() > 2048) return false;
    }
    for(const auto &br : out_br) out_code[br.at]._arg1 = out_off[br.target] - br.at - 1;
    std::vector<SQInteger> touches;
    for(auto ip : temporary_writes) {
        if(ip < 0 || ip >= p->_ninstructions) return false;
        touches.push_back(out_off[offsets[ip]]);
    }
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip)
        if(is_factory_prep[ip]) touches.push_back(out_off[offsets[ip]]);
    auto result = SQFunctionProto::Create(p->_sharedstate, out_code.size(), literals.size(), p->_nparameters,
        0, 0, 0, 0, 0);
    if(!result) return false;
    result->_stacksize = final_slots; result->_bgenerator = false; result->_varparams = 0;
    result->_name = p->_name; result->_sourcename = p->_sourcename;
    std::copy(out_code.begin(), out_code.end(), result->_instructions);
    std::copy(literals.begin(), literals.end(), result->_literals);
    out_proto = SQObjectPtr(result);
    // LLVM queries this merged list with binary_search. Factory preparations
    // can precede any of the incoming helper calls.
    std::sort(touches.begin(), touches.end());
    temporary_writes = std::move(touches);
    for(const auto &nb : new_bindings) {
        bool dup = false;
        for(const auto &ex : out_bindings) if(sq_type(ex.key) == sq_type(nb.key) && _rawval(ex.key) == _rawval(nb.key)) dup = true;
        if(!dup) out_bindings.push_back(nb);
    }
    return true;
}
