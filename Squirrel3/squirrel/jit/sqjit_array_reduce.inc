// A private array and pure callbacks make intermediate arrays unobservable.
// Fold an optional filter and map into a seeded reduction. The backend
// must still prove that the source is a local array and guard its delegates.
extern bool sq_nativeclosure_is_array_filter(SQNativeClosure *);
extern bool sq_nativeclosure_is_array_map(SQNativeClosure *);
extern bool sq_nativeclosure_is_array_reduce(SQNativeClosure *);

namespace {
enum ArrayStage { Filter, Map, Reduce };
const SQChar *const array_methods[] = {_SC("filter"), _SC("map"), _SC("reduce")};

bool array_methods_match(SQSharedState *ss, unsigned mask)
{
    if(sq_type(ss->_array_default_delegate) != OT_TABLE) return false;
    bool (*const matches[])(SQNativeClosure *) = {sq_nativeclosure_is_array_filter,
        sq_nativeclosure_is_array_map, sq_nativeclosure_is_array_reduce};
    for(unsigned stage = Filter; stage <= Reduce; ++stage) {
        if(!(mask & (1u << stage))) continue;
        SQObjectPtr method;
        const auto *name = array_methods[stage];
        if(!_table(ss->_array_default_delegate)->GetStr(name, scstrlen(name), method) ||
           sq_type(method) != OT_NATIVECLOSURE || _nativeclosure(method)->_env ||
           !matches[stage](_nativeclosure(method))) return false;
        const auto *fn = _nativeclosure(method);
        const bool seeded = stage == Reduce;
        if(fn->_nparamscheck != (seeded ? -2 : 2) || fn->_typecheck.size() != (seeded ? 3 : 2) ||
           fn->_typecheck[0] != _RT_ARRAY || fn->_typecheck[1] != (_RT_CLOSURE | _RT_NATIVECLOSURE) ||
           (seeded && fn->_typecheck[2] != -1)) return false;
    }
    return true;
}

// Reordering calls across stages requires more than an inlineable closure.
// No captures, receiver, default arguments, side effects or control flow.
// Give each invocation fresh input copies, even if it assigns a parameter.
bool inline_array_callback(SQFunctionProto *body, ArrayStage stage, SQInteger base,
    SQInteger index, SQInteger value, SQInteger acc, SQInteger predicate,
    std::vector<SQInstruction> &code)
{
    if(body->_nparameters != (stage == Map ? 2 : 3) || body->_noutervalues ||
        body->_ndefaultparams || body->_ninstructions > 64 ||
        !SQJitLeafPlan::Eligible(body, true)) return false;
    code.emplace_back(_OP_MOVE, base+1, stage == Filter ? index : stage == Map ? value : acc);
    if(stage != Map) code.emplace_back(_OP_MOVE, base+2, value);
    for(SQInteger ip=0; ip<body->_ninstructions; ++ip) {
        auto i = body->_instructions[ip];
        switch(i.op) {
        case _OP_LINE: continue;
        case _OP_LOADINT: case _OP_LOADBOOL:
            i._arg0 += base; break;
        case _OP_MOVE: case _OP_NEG: case _OP_BWNOT: case _OP_NOT:
            i._arg0 += base; i._arg1 += base; break;
        case _OP_EQ: case _OP_NE:
            if(i._arg3) return false;
            // fall through
        case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_BITW: case _OP_CMP:
            i._arg0 += base; i._arg1 += base; i._arg2 += base; break;
        case _OP_RETURN:
            if(i._arg0 == 255) return false;
            code.emplace_back(_OP_MOVE, stage == Filter ? predicate : stage == Map ? value : acc, base+i._arg1);
            return true;
        default: return false;
        }
        code.push_back(i);
    }
    return false;
}

bool lower_array_reduce(SQFunctionProto *p, SQObjectPtr *entry, SQObjectPtr &lowered,
    unsigned &mask, std::vector<SQInteger> &temporary_writes)
{
    const SQInteger count = p->_ninstructions, limit = p->_stacksize;
    if(!p->_nfunctions || limit+6 > SQJitLeafPlan::MAX_SCALAR_SLOTS) return false;
    auto *src = p->_instructions;
    std::vector<SQInstruction> body(src, src+count);
    SQInteger start=-1;
    std::vector<SQInteger> definitions(limit,-1);
    // After ruling out all captures, use plain definitions for liveness.
    // Otherwise each dynamic instruction implicitly reads every local.
    for(SQInteger ip=0; ip<count; ++ip) {
        const auto &i=src[ip];
        if(i.op == _OP_POSTFOREACH || i.op == _OP_CLOSE) return false;
        if(i.op == _OP_PREPCALLK) {
            if(i._arg2) {
                if(start<0) start=ip;
            }
            else {
                // Leave other helpers and constructors to the regular
                // inliners, including their transient class-lock retries.
                SQObjectPtr fun;
                if(i._arg1<0 || i._arg1>=p->_nliterals || sq_type(p->_literals[i._arg1])!=OT_STRING ||
                   !_table(entry[0])->GetRaw(p->_literals[i._arg1],fun) || sq_type(fun)!=OT_NATIVECLOSURE ||
                   _nativeclosure(fun)->_env || !sq_nativeclosure_is_base_array(_nativeclosure(fun))) return false;
            }
        }
        if(i.op != _OP_CLOSURE) continue;
        if(i._arg2 != 255 || i._arg0 < p->_nparameters || i._arg0 >= limit || definitions[i._arg0]>=0 ||
           i._arg1<0 || i._arg1>=p->_nfunctions || sq_type(p->_functions[i._arg1])!=OT_FUNCPROTO ||
           _funcproto(p->_functions[i._arg1])->_noutervalues) return false;
        definitions[i._arg0]=ip;
        body[ip]=SQInstruction(_OP_LOADINT,i._arg0,0);
    }
    SQBytecodeAnalysis a;
    if(start<0 || !a.Build(body.data(),count,limit)) return false;
    SQInteger end=start, receiver=src[start]._arg2, seed=0;
    SQFunctionProto *callbacks[3]={};
    SQSlotSet erased, used;
    unsigned stages=0;
    SQInteger scratch=0;
    for(unsigned stage=Filter; stage<=Reduce; ++stage) {
        const auto &prep=src[end];
        if(prep.op!=_OP_PREPCALLK || prep._arg2!=receiver || prep._arg1<0 || prep._arg1>=p->_nliterals ||
           sq_type(p->_literals[prep._arg1])!=OT_STRING) return false;
        const auto *name=array_methods[stage];
        const auto *key=_string(p->_literals[prep._arg1]);
        if(key->_len!=(SQInteger)scstrlen(name) || memcmp(key->_val,name,key->_len*sizeof(SQChar))) continue;
        SQInteger at=end+(stage==Reduce ? 3 : 2);
        if(at+1>=count) return false;
        const auto &move=src[end+1], &call=src[at];
        if(prep._arg3!=prep._arg0+1 || move.op!=_OP_MOVE || move._arg0!=prep._arg3+1 ||
           call.op!=_OP_CALL || call._arg1!=prep._arg0 || call._arg2!=prep._arg3 ||
           call._arg3!=(stage==Reduce ? 3 : 2) || call._arg0==255 ||
           (stage!=Reduce && call._arg0!=prep._arg0)) return false;
        if(stage==Reduce) {
            if(src[at-1].op!=_OP_LOADINT || src[at-1]._arg0!=prep._arg3+2) return false;
            seed=src[at-1]._arg1;
        }
        const SQInteger slot=move._arg1, def=definitions[slot];
        if(def<0 || def>=start || used.test(slot) || used.test(prep._arg2)) return false;
        for(SQInteger ip=0; ip<count; ++ip) {
            const auto &f=a.facts[ip];
            // The definition dominates its only use. No reassignments,
            // escapes, or paths jumping around it into the live interval.
            if(ip<def && f.target>def) return false;
            if(ip>def && (f.target<=def && f.target>=0)) return false;
            if(ip>def && (f.writes.test(slot) || (ip!=end+1 && f.reads.test(slot)))) return false;
        }
        used.set(slot);
        body[def]=SQInstruction(_OP_LINE);
        callbacks[stage]=_funcproto(p->_functions[src[def]._arg1]);
        scratch=std::max<SQInteger>(scratch,callbacks[stage]->_stacksize);
        stages|=1u<<stage;
        for(; end<=at; ++end) {
            if(end>start && a.leaders[end]) return false;
            erased |= a.facts[end].writes;
        }
        receiver=call._arg0;
    }
    if(!(stages & (1u<<Reduce)) || limit+6+scratch>SQJitLeafPlan::MAX_SCALAR_SLOTS) return false;
    erased.reset(receiver);
    if((erased & a.live_in[end]).any()) return false;
    for(SQInteger ip=0; ip<count; ++ip) {
        // Every placeholder must correspond to a consumed callback. An
        // unrelated closure must never turn into an integer in emitted code.
        if(src[ip].op==_OP_CLOSURE && !used.test(src[ip]._arg0)) return false;
        if(ip>=end && src[ip].op==_OP_PREPCALLK && src[ip]._arg2) return false;
    }
    const SQInteger length=limit, index=limit+1, value=limit+2, acc=limit+3, predicate=limit+4;
    std::vector<SQInstruction> loop;
    loop.emplace_back(_OP_PREPCALLK,length,p->_nliterals,src[start]._arg2,limit+5);
    loop.emplace_back(_OP_CALL,length,length,limit+5,1);
    loop.emplace_back(_OP_LOADINT,acc,seed);
    loop.emplace_back(_OP_LOADINT,index,0);
    const SQInteger header=loop.size();
    loop.emplace_back(_OP_JCMP,length,0,index,CMP_L);
    loop.emplace_back(_OP_GET,value,src[start]._arg2,index);
    SQInteger skip=-1;
    for(unsigned stage=Filter; stage<=Reduce; ++stage) {
        if(!callbacks[stage]) continue;
        if(!inline_array_callback(callbacks[stage],(ArrayStage)stage,limit+6,index,value,acc,predicate,loop)) return false;
        if(stage==Filter) {
            skip=loop.size();
            loop.emplace_back(_OP_JZ,predicate);
        }
    }
    if(skip>=0) loop[skip]._arg1=(SQInteger)loop.size()-skip-1;
    loop.emplace_back(_OP_INCL,index,index,0,1);
    loop.emplace_back(_OP_JMP,0,header-(SQInteger)loop.size()-1);
    loop[header]._arg1=(SQInteger)loop.size()-header-1;
    loop.emplace_back(_OP_MOVE,receiver,acc);
    const SQInteger delta=(SQInteger)loop.size()-(end-start);
    auto relocate=[&](SQInteger ip){ return ip>=end ? ip+delta : ip; };
    for(SQInteger ip=0; ip<count; ++ip) {
        const auto target=a.facts[ip].target;
        if(target>=0) body[ip]._arg1=relocate(target)-relocate(ip)-1;
    }
    auto *result=SQFunctionProto::Create(p->_sharedstate,count+delta,p->_nliterals+1,p->_nparameters,0,0,0,0,0);
    if(!result) return false;
    lowered=result;
    result->_stacksize=limit+6+scratch;
    result->_bgenerator=false; result->_varparams=0;
    result->_name=p->_name; result->_sourcename=p->_sourcename;
    std::copy(body.begin(),body.begin()+start,result->_instructions);
    std::copy(loop.begin(),loop.end(),result->_instructions+start);
    std::copy(body.begin()+end,body.end(),result->_instructions+end+delta);
    std::copy(p->_literals,p->_literals+p->_nliterals,result->_literals);
    result->_literals[p->_nliterals]=p->_sharedstate->_array_len_key;
    temporary_writes.push_back(start);
    mask=stages;
    return true;
}
}
