#include "sqpcheader.h"
#include "sqvm.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqtable.h"
#include "sqstring.h"
#include "sqbytecode.h"
#include "sqjit_leaf.h"
#include "sqjit_numeric_ops.h"
#include "sqjit_dynamic_array.h"
#include <algorithm>

extern bool sq_nativeclosure_is_base_array(SQNativeClosure *);

bool SQJitDynamicArrayPlan::Build(SQFunctionProto *p,const std::vector<SQInteger> &incoming,
                                  SQObjectPtr *entry,SQClosure *closure){
    lowered.Null();temporary_writes.clear();array_ctor_key.Null();vector_count=0;
    if(!p || p->_bgenerator || p->_varparams || p->_noutervalues || p->_ndefaultparams ||
       p->_ninstructions<=0 || p->_ninstructions>512 || p->_stacksize<=0 ||
       p->_stacksize>=SQJitLeafPlan::MAX_SCALAR_SLOTS || p->_nparameters<1 ||
       p->_nparameters>SQJitLeafPlan::MAX_PARAMETERS || p->_nparameters>p->_stacksize)return false;
    SQBytecodeAnalysis analysis;
    if(!analysis.Build(p->_instructions,p->_ninstructions,p->_stacksize))return false;
    SQInteger first_control=p->_ninstructions;
    for(SQInteger ip=0;ip<p->_ninstructions;++ip){
        const auto &f=analysis.facts[ip];
        if(f.target>=p->_ninstructions)return false;
        if(f.target>=0 || !f.fallthrough)first_control=std::min(first_control,ip);
    }
    struct VecInfo { SQInteger reg, create, create_prep; bool append; };
    std::vector<VecInfo> vecs;
    std::vector<SQInteger> by_reg(p->_stacksize,-1);
    std::vector<bool> prepared(p->_ninstructions,false);
    for(SQInteger ip=0;ip<p->_ninstructions;++ip){
        const auto &i=p->_instructions[ip];
        if(i.op==_OP_NEWOBJ){
            if(ip>=first_control || i._arg3!=NOT_ARRAY || i._arg1!=0 || i._arg0<p->_nparameters ||
               by_reg[i._arg0]>=0 || (SQInteger)vecs.size()>=MAX_VECTORS)return false;
            by_reg[i._arg0]=(SQInteger)vecs.size();
            vecs.push_back({i._arg0,ip,-1,false});
        }else if(ip<first_control && i.op==_OP_CALL && i._arg3==3 && i._arg0!=255 && i._arg0>=p->_nparameters &&
                 entry && closure && sq_type(entry[0])==OT_TABLE && !closure->_env){
            SQInteger prep=ip-1;
            while(prep>=0){
                if(analysis.leaders[prep+1])break;
                if(analysis.facts[prep].writes.test(i._arg1))break;
                if(analysis.facts[prep].writes.test(i._arg2)){prep=-1;break;}
                --prep;
            }
            if(prep<0 || prepared[prep])continue;
            const auto &op=p->_instructions[prep];
            if(op.op!=_OP_PREPCALLK || op._arg2!=0 || op._arg0!=i._arg1 || op._arg3!=i._arg2 ||
               op._arg0==op._arg3 || op._arg1<0 || op._arg1>=p->_nliterals)continue;
            bool ok=true;
            for(SQInteger at=prep+1;at<=ip;++at)if(analysis.leaders[at])ok=false;
            for(SQInteger at=prep+1;at<ip;++at)
                if(analysis.facts[at].reads.test(op._arg0) || analysis.facts[at].reads.test(op._arg3))ok=false;
            if(ip+1<p->_ninstructions)for(SQInteger r:{(SQInteger)op._arg0,(SQInteger)op._arg3})
                if(r!=i._arg0 && analysis.live_in[ip+1].test(r))ok=false;
            if(!ok)continue;
            const auto &key=p->_literals[op._arg1];
            if(sq_type(key)!=OT_STRING || _string(key)->_len!=5 || memcmp(_stringval(key),_SC("array"),5*sizeof(SQChar)))continue;
            SQObjectPtr val;
            if(!_table(entry[0])->GetRaw(key,val) || sq_type(val)!=OT_NATIVECLOSURE ||
               _nativeclosure(val)->_env || !sq_nativeclosure_is_base_array(_nativeclosure(val)))continue;
            if(by_reg[i._arg0]>=0 || (SQInteger)vecs.size()>=MAX_VECTORS)return false;
            by_reg[i._arg0]=(SQInteger)vecs.size();
            vecs.push_back({i._arg0,ip,prep,false});
            prepared[prep]=true;
            array_ctor_key=key;
        }
    }
    if(vecs.empty())return false;
    SQInteger last_create=-1;
    for(const auto &v:vecs)last_create=std::max(last_create,v.create);
    for(SQInteger ip=0;ip<p->_ninstructions;++ip){
        const auto &f=analysis.facts[ip];
        if(f.target>=0 && (ip<last_create || f.target<=last_create))return false;
    }
    std::vector<SQInstruction> code(p->_instructions,p->_instructions+p->_ninstructions);
    for(SQInteger v=0;v<(SQInteger)vecs.size();++v){
        if(vecs[v].create_prep>=0){
            code[vecs[v].create_prep]=SQInstruction(_OP_LINE);
            temporary_writes.push_back(vecs[v].create_prep);
            const auto &ci=p->_instructions[vecs[v].create];
            code[vecs[v].create]=SQInstruction(SQJIT_OP_VECTOR_ALLOC,vecs[v].reg,ci._arg2+1,ci._arg2+2,v);
        }else{
            code[vecs[v].create]=SQInstruction(_OP_LOADINT,vecs[v].reg,0);
        }
    }
    for(SQInteger ip=0;ip<p->_ninstructions;++ip){
        const auto &i=p->_instructions[ip];const auto &f=analysis.facts[ip];
        if(i.op==_OP_JCMP)temporary_writes.push_back(ip);
        for(SQInteger v=0;v<(SQInteger)vecs.size();++v){
            if(ip<=vecs[v].create)continue;
            if(f.writes.test(vecs[v].reg))return false;
            if(!f.reads.test(vecs[v].reg))continue;
            if(i.op==_OP_GET && i._arg1==vecs[v].reg && i._arg2!=vecs[v].reg && by_reg[i._arg2]<0){
                code[ip]=SQInstruction(SQJIT_OP_VECTOR_GET,i._arg0,i._arg2,v,0);temporary_writes.push_back(ip);
            }else if(i.op==_OP_GETK && i._arg2==vecs[v].reg){
                if(i._arg1<0 || i._arg1>=p->_nliterals || sq_type(p->_literals[i._arg1])!=OT_INTEGER)return false;
                code[ip]=SQInstruction(SQJIT_OP_VECTOR_GET,i._arg0,i._arg1,v,1);temporary_writes.push_back(ip);
            }else if(i.op==_OP_SET && i._arg1==vecs[v].reg && i._arg2!=vecs[v].reg && i._arg3!=vecs[v].reg &&
                     by_reg[i._arg2]<0 && by_reg[i._arg3]<0){
                SQInteger dst=i._arg0==255?p->_stacksize:(SQInteger)i._arg0;
                code[ip]=SQInstruction(SQJIT_OP_VECTOR_SET,dst,i._arg2,i._arg3,v);temporary_writes.push_back(ip);
            }else if(i.op!=_OP_PREPCALLK || i._arg2!=vecs[v].reg)return false;
        }
        if(i.op!=_OP_CALL)continue;
        bool is_ctor=false;
        for(const auto &v:vecs)if(v.create==ip && v.create_prep>=0){is_ctor=true;break;}
        if(is_ctor)continue;
        SQInteger prep=ip-1;
        while(prep>=0){
            if(analysis.leaders[prep+1])break;
            if(analysis.facts[prep].writes.test(i._arg1))break;
            if(analysis.facts[prep].writes.test(i._arg2)){prep=-1;break;}
            --prep;
        }
        if(prep<0 || prepared[prep])return false;
        const auto &op=p->_instructions[prep];
        if(op.op!=_OP_PREPCALLK || op._arg0!=i._arg1 || op._arg3!=i._arg2 || op._arg0==op._arg3 ||
           op._arg1<0 || op._arg1>=p->_nliterals)return false;
        SQInteger v=op._arg2>=0 && op._arg2<p->_stacksize?by_reg[op._arg2]:-1;
        if(v<0 || prep<=vecs[v].create)return false;
        for(SQInteger at=prep+1;at<=ip;++at)if(analysis.leaders[at])return false;
        for(SQInteger at=prep+1;at<ip;++at)
            if(analysis.facts[at].reads.test(op._arg0) || analysis.facts[at].reads.test(op._arg3))return false;
        if(ip+1<p->_ninstructions)for(SQInteger r:{(SQInteger)op._arg0,(SQInteger)op._arg3})
            if(r!=i._arg0 && analysis.live_in[ip+1].test(r))return false;
        const auto &key=p->_literals[op._arg1];if(sq_type(key)!=OT_STRING)return false;
        auto name=[&](const SQChar *s,SQInteger n){return _string(key)->_len==n && !memcmp(_stringval(key),s,n*sizeof(SQChar));};
        if((name(_SC("append"),6) || name(_SC("push"),4)) && i._arg3==2){
            if(i._arg0!=255 && ip+1<p->_ninstructions && analysis.live_in[ip+1].test(i._arg0))return false;
            code[ip]=SQInstruction(SQJIT_OP_VECTOR_APPEND,p->_stacksize,i._arg2+1,v);vecs[v].append=true;
        }else if(name(_SC("len"),3) && i._arg3==1)
            code[ip]=SQInstruction(SQJIT_OP_VECTOR_LEN,i._arg0==255?p->_stacksize:(SQInteger)i._arg0,v);
        else return false;
        code[prep]=SQInstruction(_OP_LINE);prepared[prep]=true;
        temporary_writes.push_back(prep);
    }
    for(const auto &v:vecs)if(!v.append && v.create_prep<0)return false;
    for(SQInteger ip=0;ip<p->_ninstructions;++ip)if(p->_instructions[ip].op==_OP_PREPCALLK && !prepared[ip])return false;
    for(auto ip:incoming){if(ip<0 || ip>=p->_ninstructions)return false;temporary_writes.push_back(ip);}
    std::sort(temporary_writes.begin(),temporary_writes.end());temporary_writes.erase(std::unique(temporary_writes.begin(),temporary_writes.end()),temporary_writes.end());
    auto result=SQFunctionProto::Create(p->_sharedstate,code.size(),p->_nliterals,p->_nparameters,0,0,0,0,0);
    if(!result)return false;
    lowered=SQObjectPtr(result);vector_count=(SQInteger)vecs.size();
    result->_stacksize=p->_stacksize+1;result->_bgenerator=false;result->_varparams=0;
    result->_name=p->_name;result->_sourcename=p->_sourcename;
    std::copy(code.begin(),code.end(),result->_instructions);std::copy(p->_literals,p->_literals+p->_nliterals,result->_literals);
    return true;
}
SQFunctionProto *SQJitDynamicArrayPlan::Lowered() const {return sq_type(lowered)==OT_FUNCPROTO?_funcproto(lowered):nullptr;}
