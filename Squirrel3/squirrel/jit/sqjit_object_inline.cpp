#include "sqpcheader.h"
#include "sqvm.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqtable.h"
#include "sqclass.h"
#include "sqstring.h"
#include "sqbytecode.h"
#include "sqjit_leaf.h"
#include "sqjit_numeric_ops.h"
#include "sqjit_object_inline.h"
#include "sqjit_platform.h"
#include <algorithm>
#include <map>
#include <set>
#include <cstdint>

extern bool sq_nativeclosure_is_base_array(SQNativeClosure *);

namespace {
bool same(const SQObject &a,const SQObject &b){return sq_type(a)==sq_type(b) && _rawval(a)==_rawval(b);}
bool callable(const SQObject &v){return sq_type(v)==OT_CLOSURE || sq_type(v)==OT_NATIVECLOSURE;}
bool snapshot(SQClass *c,const SQObjectPtr &key,SQJitClassBinding &b){
    if(!c->_locked || c->_udsize || c->_hook || c->_typetag || c->_defaultvalues.size()>16)return false;
    b.key=key;b.target=SQObjectPtr(c->GetWeakRef(OT_CLASS));
    b.base=c->_base?SQObjectPtr(c->_base->GetWeakRef(OT_CLASS)):SQObjectPtr();
    b.constructor=c->_constructoridx;
    b.fields.resize(c->_defaultvalues.size());
    for(SQUnsignedInteger n=0;n<c->_defaultvalues.size();++n){
        const auto &v=c->_defaultvalues[n].val;auto t=sq_type(v);
        if(t!=OT_NULL && t!=OT_INTEGER && t!=OT_FLOAT && t!=OT_BOOL && t!=OT_STRING)return false;
        b.defaults.push_back(v);
    }
    SQObjectPtr iter,member,index;SQInteger next;
    while((next=c->_members->Next(false,iter,member,index))!=-1){
        iter=next;if(!_isfield(index))continue;
        if(sq_type(member)!=OT_STRING || _member_idx(index)>=(SQInteger)b.fields.size())return false;
        b.fields[_member_idx(index)]=member;
    }
    for(auto &field:b.fields)if(sq_type(field)!=OT_STRING)return false;
    for(SQUnsignedInteger n=0;n<c->_methods.size();++n){
        const auto &v=c->_methods[n].val;if(!callable(v))return false;
        b.methods.push_back(SQObjectPtr(_refcounted(v)->GetWeakRef(sq_type(v))));
    }
    for(SQInteger n=0;n<MT_LAST;++n){
        const auto &v=c->_metamethods[n];if(sq_type(v)!=OT_NULL && !callable(v))return false;
        b.metamethods.push_back(sq_type(v)==OT_NULL?SQObjectPtr():SQObjectPtr(_refcounted(v)->GetWeakRef(sq_type(v))));
    }
    return true;
}
SQInteger key_literal(SQFunctionProto *p,const SQBytecodeAnalysis &a,SQInteger ip,SQInteger reg){
    for(SQInteger at=ip-1;at>=0;--at){
        if(a.leaders[at+1]){
            // Allow crossing an acyclic SESE sub-region (e.g., an inlined RHS expression
            // between loading the key and executing _OP_SET) if reg is untouched.
            bool ok_sese=true;
            SQInteger def=-1;
            for(SQInteger j=at;j>=0;--j){
                if(a.facts[j].writes.test(reg)){def=j;break;}
            }
            if(def>=0){
                const auto &di=p->_instructions[def];
                SQInteger lit=-1;
                if(di.op==_OP_LOAD && di._arg0==reg)lit=di._arg1;
                else if(di.op==_OP_DLOAD)lit=(di._arg2==reg)?di._arg3:di._arg1;
                if(lit>=0){
                    for(SQInteger j=def+1;j<ip;++j){
                        if(a.facts[j].writes.test(reg)){ok_sese=false;break;}
                        SQInteger t=a.facts[j].target;
                        if(t>=0 && (t<=j || t>ip)){ok_sese=false;break;}
                    }
                    if(ok_sese){
                        for(SQInteger j=0;j<p->_ninstructions;++j){
                            if(j>def && j<ip)continue;
                            SQInteger t=a.facts[j].target;
                            if(t>def && t<=ip){ok_sese=false;break;}
                        }
                    }
                    if(ok_sese)return lit;
                }
            }
            return -1;
        }
        if(!a.facts[at].writes.test(reg))continue;
        const auto &i=p->_instructions[at];
        if(i.op==_OP_LOAD)return i._arg1;
        if(i.op==_OP_DLOAD)return i._arg2==reg?i._arg3:i._arg1;
        if(i.op==_OP_MOVE){reg=i._arg1;continue;}
        if(i.op==_OP_DMOVE){reg=i._arg2==reg && i._arg3!=i._arg0?i._arg3:i._arg1;continue;}
        return -1;
    }
    return -1;
}
bool const_int(SQFunctionProto *p,const SQBytecodeAnalysis &a,SQInteger ip,SQInteger reg,SQInteger &out){
    for(SQInteger at=ip-1;at>=0;--at){
        if(a.leaders[at+1])return false;
        if(!a.facts[at].writes.test(reg))continue;
        const auto &op=p->_instructions[at];
        if(op.op==_OP_LOADINT && op._arg0==reg){out=(SQInt32)op._arg1;return true;}
        SQInteger literal=-1;
        if((op.op==_OP_LOAD || op.op==_OP_DLOAD) && op._arg0==reg)literal=op._arg1;
        if(op.op==_OP_DLOAD && op._arg2==reg)literal=op._arg3;
        if(literal>=0 && literal<p->_nliterals && sq_type(p->_literals[literal])==OT_INTEGER){
            out=_integer(p->_literals[literal]);return true;
        }
        if(op.op==_OP_MOVE){reg=op._arg1;continue;}
        if(op.op==_OP_DMOVE){reg=op._arg2==reg && op._arg3!=op._arg0?op._arg3:op._arg1;continue;}
        return false;
    }
    return false;
}
using Refs=uint64_t;
struct Object {SQInteger klass;bool array;std::map<SQString *,Refs> fields;Refs values=0;Object(SQInteger k,bool a):klass(k),array(a){}};
// This analysis only finds candidate methods. The graph pass independently
// proves each inserted class guard at its exact program point before erasing it.
bool infer(SQFunctionProto *p,const SQBytecodeAnalysis &a,std::vector<std::vector<Refs>> &states,std::vector<Object> &objects){
    std::vector<SQInteger> created(p->_ninstructions,-1);
    for(SQInteger ip=0;ip<p->_ninstructions;++ip){const auto &i=p->_instructions[ip];if(i.op==_OP_NEWOBJ || i.op==SQJIT_OP_INSTANCE){
        if(objects.size()==64)return false;created[ip]=objects.size();objects.emplace_back(i.op==SQJIT_OP_INSTANCE?i._arg1:-1,i.op==_OP_NEWOBJ && i._arg3==NOT_ARRAY);
    }}
    states.resize(p->_ninstructions);states[0].assign(p->_stacksize,0);
    bool changed=true;unsigned visits=0;
    while(changed){
        if(++visits>256)return false;changed=false;
        for(SQInteger ip=0;ip<p->_ninstructions;++ip){
            if(states[ip].empty())continue;const auto &i=p->_instructions[ip];const auto in=states[ip];auto out=in;
            for(SQInteger r=0;r<p->_stacksize;++r)if(a.facts[ip].writes.test(r))out[r]=0;
            if(created[ip]>=0)out[i._arg0]=Refs(1)<<created[ip];
            else if(i.op==SQJIT_OP_CLASS_GUARD){
                Refs filtered=0;
                for(size_t n=0;n<objects.size();++n)if((in[i._arg0]&(Refs(1)<<n)) && objects[n].klass==i._arg1)filtered|=Refs(1)<<n;
                out[i._arg0]=filtered;
            }
            else if(i.op==_OP_MOVE || i.op==_OP_DMOVE){out[i._arg0]=in[i._arg1];if(i.op==_OP_DMOVE)out[i._arg2]=i._arg3==i._arg0?out[i._arg0]:in[i._arg3];}
            else if(i.op==_OP_GET || i.op==_OP_GETK || i.op==_OP_SET || i.op==_OP_NEWSLOT || i.op==_OP_APPENDARRAY){
                SQInteger owner=i.op==_OP_GETK?i._arg2:i.op==_OP_APPENDARRAY?i._arg0:i._arg1;
                SQInteger lit=i.op==_OP_GETK?i._arg1:i.op==_OP_APPENDARRAY?-1:key_literal(p,a,ip,i._arg2);
                SQString *key=lit>=0 && lit<p->_nliterals && sq_type(p->_literals[lit])==OT_STRING?_string(p->_literals[lit]):nullptr;
                Refs value=0;
                for(size_t n=0;n<objects.size();++n)if(in[owner]&(Refs(1)<<n)){
                    auto &o=objects[n];
                    if(i.op==_OP_GET || i.op==_OP_GETK){if(o.array)value|=o.values;else if(key)value|=o.fields[key];else for(const auto &f:o.fields)value|=f.second;}
                    else {
                        Refs incoming=i.op==_OP_APPENDARRAY?(i._arg2==AAT_STACK?in[i._arg1]:0):in[i._arg3];
                        auto add=[&](Refs &field){Refs next=field|incoming;if(next!=field){field=next;changed=true;}};
                        if(o.array)add(o.values);else if(key)add(o.fields[key]);else for(auto &f:o.fields)add(f.second);
                    }
                }
                if(i.op==_OP_GET || i.op==_OP_GETK)out[i._arg0]=value;
                else if(i.op==_OP_SET && i._arg0!=255)out[i._arg0]=in[i._arg3];
            }
            auto merge=[&](SQInteger target,const std::vector<Refs> &state){
                if(target<0 || target>=p->_ninstructions)return;
                if(states[target].empty()){states[target]=state;changed=true;return;}
                for(SQInteger r=0;r<p->_stacksize;++r){auto value=states[target][r]|state[r];if(value!=states[target][r]){states[target][r]=value;changed=true;}}
            };
            if(i.op==_OP_JZ && ip>0 && !a.leaders[ip] &&
               p->_instructions[ip-1].op==SQJIT_OP_CLASS_IS &&
               p->_instructions[ip-1]._arg0==i._arg0 &&
               p->_instructions[ip-1]._arg0!=p->_instructions[ip-1]._arg2){
                const auto &prev=p->_instructions[ip-1];
                SQInteger recv=prev._arg2,klass=prev._arg1;
                Refs match=0,other=0;
                for(size_t n=0;n<objects.size();++n)if(in[recv]&(Refs(1)<<n)){
                    if(objects[n].klass==klass)match|=Refs(1)<<n; else other|=Refs(1)<<n;
                }
                if(match){auto t=out;t[recv]=match;merge(ip+1,t);}
                if(other){auto f=out;f[recv]=other;merge(a.facts[ip].target,f);}
            }else{
                if(a.facts[ip].fallthrough)merge(ip+1,out);
                if(a.facts[ip].target>=0)merge(a.facts[ip].target,out);
            }
        }
    }
    return true;
}
bool body_supported(SQFunctionProto *p){
    if(!p || p->_bgenerator || p->_varparams || p->_noutervalues || p->_ninstructions<=0 || p->_ninstructions>128)return false;
    SQBytecodeAnalysis a;if(!a.Build(p->_instructions,p->_ninstructions,p->_stacksize))return false;
    for(SQInteger ip=0;ip<p->_ninstructions;++ip){const auto &i=p->_instructions[ip];
        if(a.facts[ip].target>=p->_ninstructions)return false;
        switch(i.op){
        case _OP_LINE:case _OP_LOAD:case _OP_DLOAD:case _OP_LOADINT:case _OP_LOADFLOAT:case _OP_LOADBOOL:case _OP_LOADNULLS:
        case _OP_MOVE:case _OP_DMOVE:case _OP_GET:case _OP_GETK:case _OP_SET:case _OP_APPENDARRAY:
        case _OP_ADD:case _OP_SUB:case _OP_MUL:case _OP_DIV:case _OP_MOD:case _OP_NEG:
        case _OP_BITW:case _OP_BWNOT:case _OP_NOT:case _OP_AND:case _OP_OR:
        case _OP_EQ:case _OP_NE:case _OP_CMP:case _OP_JCMP:case _OP_JZ:case _OP_JMP:
        case _OP_RETURN:case _OP_INCL:case _OP_PINCL:case _OP_CALL:case _OP_TAILCALL:case _OP_PREPCALL:case _OP_PREPCALLK:
        case _OP_GETBASE:case _OP_THROW:break;
        case _OP_NEWOBJ:if(i._arg3!=NOT_ARRAY)return false;break;
        default:return false;
        }
        if((i.op==_OP_LOAD || i.op==_OP_DLOAD || i.op==_OP_GETK || i.op==_OP_PREPCALLK || ((i.op==_OP_EQ || i.op==_OP_NE)&&i._arg3) || (i.op==_OP_APPENDARRAY && i._arg2==AAT_LITERAL)) && (i._arg1<0 || i._arg1>=p->_nliterals))return false;
        if(i.op==_OP_DLOAD && i._arg3>=p->_nliterals)return false;
    }
    return true;
}
}

bool sqjit_class_bindings_match(const std::vector<SQJitClassBinding> &bindings,SQObjectPtr *entry,SQClosure *closure){
    if(!closure || closure->_env || sq_type(entry[0])!=OT_TABLE)return false;
    for(const auto &b:bindings){
        const auto &expected=_weakref(b.target)->_obj;
        if(sq_type(expected)!=OT_CLASS)return false;
        if(sq_type(b.key)!=OT_NULL){
            SQObjectPtr value;
            if(!_table(entry[0])->GetRaw(b.key,value) || !same(value,expected))return false;
        }
        auto c=_class(expected);
        if(sq_type(b.base)==OT_NULL){
            if(c->_base)return false;
        }else{
            const auto &expected_base=_weakref(b.base)->_obj;
            if(!c->_base || sq_type(expected_base)!=OT_CLASS || _class(expected_base)!=c->_base)return false;
        }
        if(!c->_locked || c->_udsize || c->_hook || c->_typetag || c->_constructoridx!=b.constructor ||
           c->_defaultvalues.size()!=b.defaults.size() || c->_methods.size()!=b.methods.size())return false;
        for(size_t n=0;n<b.defaults.size();++n){
            if(!same(c->_defaultvalues[n].val,b.defaults[n]))return false;
            auto idx=c->_members->GetRawSlot(b.fields[n]);if(!idx || !_isfield(*idx) || _member_idx(*idx)!=(SQInteger)n)return false;
        }
        for(size_t n=0;n<b.root_keys.size();++n){
            const auto &method=_weakref(b.root_methods[n])->_obj;SQObjectPtr shadow;
            if(sq_type(c->_metamethods[MT_GET])!=OT_NULL ||
               _table(closure->_function->_sharedstate->_instance_default_delegate)->Get(b.root_keys[n],shadow) || c->_members->GetRawSlot(b.root_keys[n]) || sq_type(method)!=OT_CLOSURE || !_closure(method)->_root ||
               !same(_closure(method)->_root->_obj,entry[0]))return false;
        }
        for(size_t n=0;n<b.methods.size();++n)if(!same(c->_methods[n].val,_weakref(b.methods[n])->_obj))return false;
        for(SQInteger n=0;n<MT_LAST;++n){const SQObject &v=sq_type(b.metamethods[n])==OT_NULL?static_cast<const SQObject &>(b.metamethods[n]):_weakref(b.metamethods[n])->_obj;if(!same(c->_metamethods[n],v))return false;}
    }
    return true;
}

bool SQJitObjectInlinePlan::Build(SQFunctionProto *original,SQObjectPtr *entry,SQClosure *closure,
    const std::vector<SQInteger> &incoming,bool indexed_cells){
    lowered.Null();bindings.clear();array_ctor_key.Null();temporary_writes=incoming;retry=false;
    if(!original || !entry || !closure || closure->_env || sq_type(entry[0])!=OT_TABLE || original->_bgenerator ||
       original->_varparams || original->_noutervalues || original->_ndefaultparams || original->_ninstructions<=0 || original->_ninstructions>4096)return false;
    SQFunctionProto *p=original;bool expanded=false;
    auto find_or_bind=[&](SQClass *c,const SQObjectPtr &key)->SQInteger {
        if(!c->_locked){retry=true;return -1;}
        SQObjectPtr target(c);
        for(size_t n=0;n<bindings.size();++n){
            if(same(_weakref(bindings[n].target)->_obj,target)){
                if(sq_type(key)==OT_NULL || same(bindings[n].key,key))return (SQInteger)n;
                if(sq_type(bindings[n].key)==OT_NULL){bindings[n].key=key;return (SQInteger)n;}
            }
        }
        if(bindings.size()>=16)return -1;
        SQJitClassBinding b;if(!snapshot(c,key,b))return -1;
        bindings.push_back(b);return (SQInteger)bindings.size()-1;
    };
    enum CallKind { CALL_NONE, CALL_META, CALL_META_GET, CALL_META_SET, CALL_ARRAY, CALL_CTOR, CALL_BASE, CALL_METHOD };
    // A directly recursive method can keep introducing new allocations and
    // new call sites on every round. Preserve the immediate caller through
    // bytecode expansion so x64 can switch to native recursive arena calls.
    std::map<SQInteger, SQFunctionProto *> callers;
    for(unsigned round=0;round<256;++round){
        SQBytecodeAnalysis analysis;if(!analysis.Build(p->_instructions,p->_ninstructions,p->_stacksize))return false;
        std::vector<std::vector<Refs>> states;std::vector<Object> objects;
        if(!infer(p,analysis,states,objects))return false;
        CallKind kind=CALL_NONE;
        SQInteger call=-1,prepare=-1,klass=-1,arr_len=0,call_key_lit=-1;
        SQClosure *callee=nullptr;
        std::vector<SQInteger> arm_klasses;
        std::vector<SQClosure *> arm_callees;
        for(SQInteger ip=0;ip<p->_ninstructions;++ip){const auto &i=p->_instructions[ip];
            if(states[ip].empty())continue;
            if(i.op==_OP_ADD || i.op==_OP_SUB || i.op==_OP_MUL){
                SQInteger candidate=-1;
                for(size_t n=0;n<objects.size();++n)if((states[ip][i._arg2]&(Refs(1)<<n)) && objects[n].klass>=0){
                    if(candidate>=0 && candidate!=objects[n].klass){candidate=-2;break;}candidate=objects[n].klass;
                }
                if(candidate>=0 && candidate<(SQInteger)bindings.size()){
                    const auto &cl=_weakref(bindings[candidate].target)->_obj;
                    if(sq_type(cl)!=OT_CLASS)return false;
                    const auto &method=_class(cl)->_metamethods[i.op==_OP_ADD?MT_ADD:i.op==_OP_SUB?MT_SUB:MT_MUL];
                    if(sq_type(method)==OT_CLOSURE && !_closure(method)->_env && _closure(method)->_function->_nparameters==2 && body_supported(_closure(method)->_function)){
                        kind=CALL_META;call=ip;klass=candidate;callee=_closure(method);break;
                    }
                }
                continue;
            }
            if(i.op==_OP_GETK || i.op==_OP_GET || i.op==_OP_SET){
                SQInteger recv_reg=(i.op==_OP_GETK)?i._arg2:i._arg1;
                SQInteger klit=(i.op==_OP_GETK)?i._arg1:key_literal(p,analysis,ip,i._arg2);
                SQInteger candidate=-1;bool all_cls=true;
                Refs refs=states[ip][recv_reg];
                for(size_t n=0;n<objects.size();++n)if(refs&(Refs(1)<<n)){
                    if(objects[n].klass<0){all_cls=false;break;}
                    if(candidate>=0 && candidate!=objects[n].klass){candidate=-2;break;}
                    candidate=objects[n].klass;
                }
                if(all_cls && candidate>=0 && candidate<(SQInteger)bindings.size() &&
                   klit>=0 && klit<p->_nliterals && sq_type(p->_literals[klit])==OT_STRING){
                    const auto &cl=_weakref(bindings[candidate].target)->_obj;
                    if(sq_type(cl)!=OT_CLASS)return false;
                    auto c=_class(cl);
                    const auto &key=p->_literals[klit];
                    if(!c->_members->GetRawSlot(key)){
                        const auto &mm=c->_metamethods[i.op==_OP_SET?MT_SET:MT_GET];
                        SQInteger want_params=(i.op==_OP_SET)?3:2;
                        if(sq_type(mm)==OT_CLOSURE && !_closure(mm)->_env &&
                           _closure(mm)->_function->_nparameters==want_params &&
                           body_supported(_closure(mm)->_function)){
                            kind=(i.op==_OP_SET)?CALL_META_SET:CALL_META_GET;
                            call=ip;klass=candidate;callee=_closure(mm);call_key_lit=klit;break;
                        }
                    }
                }
                continue;
            }
            // The compiler leaves an ordinary return after a tail call for
            // targets that cannot reuse the frame. Keep that return when
            // expanding a proven synchronous method into private slots.
            if(i.op==_OP_TAILCALL){
                if(ip+1>=p->_ninstructions || i._arg0==255)continue;
                const auto &ret=p->_instructions[ip+1];
                if(ret.op!=_OP_RETURN || ret._arg0==255 || ret._arg1!=i._arg0)continue;
            }else if(i.op!=_OP_CALL)continue;
            if(i._arg3<1)continue;
            // Scan backwards for matching _OP_PREPCALLK or SQJIT_OP_BASE_METHOD in an acyclic SESE region [at, ip].
            SQInteger at=ip-1;
            while(at>=0){
                if(analysis.facts[at].writes.test(i._arg1))break;
                --at;
            }
            if(at<0 || states[at].empty())continue;
            const auto &prep=p->_instructions[at];
            bool is_base=(prep.op==SQJIT_OP_BASE_METHOD);
            SQInteger prep_key_lit=-1;
            if(is_base){
                if(prep._arg0!=i._arg1 || prep._arg0==i._arg2 || prep._arg2<0 || prep._arg2>=p->_nliterals)continue;
                prep_key_lit=prep._arg2;
            }else if(prep.op==_OP_PREPCALLK){
                if(prep._arg0!=i._arg1 || prep._arg3!=i._arg2 || prep._arg0==prep._arg3 || prep._arg1<0 || prep._arg1>=p->_nliterals)continue;
                prep_key_lit=prep._arg1;
            }else if(prep.op==_OP_PREPCALL){
                if(prep._arg0!=i._arg1 || prep._arg3!=i._arg2 || prep._arg0==prep._arg3)continue;
                prep_key_lit=key_literal(p,analysis,at,prep._arg1);
                if(prep_key_lit<0 || prep_key_lit>=p->_nliterals)continue;
            }else continue;
            bool safe=true;
            for(SQInteger j=at+1;j<ip;++j){
                const auto &jf=analysis.facts[j];
                if(jf.reads.test(prep._arg0) || jf.writes.test(prep._arg0)){safe=false;break;}
                if(!is_base && (jf.reads.test(prep._arg3) || jf.writes.test(prep._arg3))){safe=false;break;}
                if(!jf.fallthrough && jf.target<0){safe=false;break;}
                if(jf.target>=0 && (jf.target<=j || jf.target>ip)){safe=false;break;}
            }
            if(safe){
                for(SQInteger j=0;j<p->_ninstructions;++j){
                    if(j>at && j<ip)continue;
                    SQInteger t=analysis.facts[j].target;
                    if(t>at && t<=ip){safe=false;break;}
                }
            }
            if(safe && ip+1<p->_ninstructions){
                if(prep._arg0!=i._arg0 && analysis.live_in[ip+1].test(prep._arg0))safe=false;
                if(!is_base && prep._arg3!=i._arg0 && analysis.live_in[ip+1].test(prep._arg3))safe=false;
            }
            if(!safe)continue;
            if(is_base){
                const auto &key=p->_literals[prep._arg2];if(sq_type(key)!=OT_STRING)continue;
                SQInteger base_klass=prep._arg1;
                if(base_klass<0 || base_klass>=(SQInteger)bindings.size())continue;
                const auto &bcl=_weakref(bindings[base_klass].target)->_obj;if(sq_type(bcl)!=OT_CLASS)return false;
                auto bc=_class(bcl);auto idx=bc->_members->GetRawSlot(key);
                if(!idx || !_ismethod(*idx))continue;
                SQObjectPtr target=bc->_methods[_member_idx(*idx)].val;
                if(sq_type(target)!=OT_CLOSURE || _closure(target)->_env || _closure(target)->_function->_nparameters!=i._arg3 || !body_supported(_closure(target)->_function))continue;
                SQInteger recv_klass=-1;bool ok=true;
                Refs refs=states[ip][i._arg2];
                for(size_t n=0;n<objects.size();++n)if(refs&(Refs(1)<<n)){
                    if(objects[n].klass<0){ok=false;break;}
                    if(recv_klass>=0 && recv_klass!=objects[n].klass){ok=false;break;}
                    recv_klass=objects[n].klass;
                }
                if(!ok || recv_klass<0 || recv_klass>=(SQInteger)bindings.size())continue;
                kind=CALL_BASE;call=ip;prepare=at;klass=recv_klass;callee=_closure(target);break;
            }
            const auto &key=p->_literals[prep_key_lit];if(sq_type(key)!=OT_STRING)continue;
            SQObjectPtr target;
            if(prep._arg2==0 && _table(entry[0])->GetRaw(key,target)){
                if(sq_type(target)==OT_CLASS){
                    auto c=_class(target);
                    SQInteger candidate=find_or_bind(c,key);
                    if(candidate<0)return false;
                    SQObjectPtr ctor_obj;
                    if(c->GetConstructor(ctor_obj)){
                        if(sq_type(ctor_obj)!=OT_CLOSURE || _closure(ctor_obj)->_env || _closure(ctor_obj)->_function->_nparameters!=i._arg3 || !body_supported(_closure(ctor_obj)->_function))continue;
                        callee=_closure(ctor_obj);
                    }else{
                        if(i._arg3!=1)continue;
                        callee=nullptr;
                    }
                    kind=CALL_CTOR;call=ip;prepare=at;klass=candidate;break;
                }
                if((!bindings.empty() || (indexed_cells && i._arg3==3)) &&
                   (i._arg3==2 || i._arg3==3) && sq_type(target)==OT_NATIVECLOSURE && !_nativeclosure(target)->_env &&
                   sq_nativeclosure_is_base_array(_nativeclosure(target))){
                    SQInteger len=0;
                    if(const_int(p,analysis,ip,i._arg2+1,len) && len>=1 && len<=(indexed_cells?128:32) &&
                       (sq_type(array_ctor_key)==OT_NULL || same(array_ctor_key,key))){
                        array_ctor_key=key;
                        kind=CALL_ARRAY;call=ip;prepare=at;arr_len=len;break;
                    }
                }
                continue;
            }
            Refs refs=states[at][prep._arg2];
            if(!refs)continue;
            std::vector<SQInteger> klasses;
            bool all_class=true;
            for(size_t n=0;n<objects.size();++n)if(refs&(Refs(1)<<n)){
                if(objects[n].klass<0){all_class=false;break;}
                if(std::find(klasses.begin(),klasses.end(),objects[n].klass)==klasses.end())klasses.push_back(objects[n].klass);
            }
            if(!all_class || klasses.empty() || klasses.size()>8)continue;
            std::vector<SQClosure *> callees;
            bool ok=true;
            for(auto k:klasses){
                if(k<0 || k>=(SQInteger)bindings.size()){ok=false;break;}
                const auto &cl=_weakref(bindings[k].target)->_obj;if(sq_type(cl)!=OT_CLASS)return false;
                auto c=_class(cl);auto idx=c->_members->GetRawSlot(key);
                if(!idx || !_ismethod(*idx)){ok=false;break;}
                SQObjectPtr m=c->_methods[_member_idx(*idx)].val;
                if(sq_type(m)!=OT_CLOSURE || _closure(m)->_env || _closure(m)->_function->_nparameters!=i._arg3 || !body_supported(_closure(m)->_function)){ok=false;break;}
                callees.push_back(_closure(m));
            }
            if(!ok)continue;
            kind=CALL_METHOD;call=ip;prepare=at;call_key_lit=prep_key_lit;arm_klasses=std::move(klasses);arm_callees=std::move(callees);break;
        }
        if(call<0){
            if(!expanded)return false;
            // Clean up any unreachable residual fallback PREPCALLK+CALL pairs.
            for(SQInteger ip=0;ip+1<p->_ninstructions;++ip){
                if(!states[ip].empty())continue;
                const auto &op0=p->_instructions[ip];
                const auto &op1=p->_instructions[ip+1];
                if(op0.op==_OP_PREPCALLK && op1.op==_OP_CALL && op1._arg1==op0._arg0 && op1._arg2==op0._arg3){
                    p->_instructions[ip]=SQInstruction(SQJIT_OP_CLASS_GUARD,op0._arg2,-2,0,0);
                    p->_instructions[ip+1]=SQInstruction(_OP_LINE,0,0,0,0);
                }
            }
            return true;
        }
        const auto &i=p->_instructions[call];
        std::map<SQInteger, SQFunctionProto *> next_callers;
        const auto &prep=p->_instructions[prepare>=0?prepare:call];
        std::vector<SQObjectPtr> literals(p->_literals,p->_literals+p->_nliterals);
        auto lit=[&](const SQObjectPtr &v){for(size_t n=0;n<literals.size();++n)if(same(v,literals[n]))return (SQInteger)n;literals.push_back(v);return (SQInteger)literals.size()-1;};
        std::vector<SQInstruction> code;std::vector<SQInteger> offsets(p->_ninstructions);
        struct Fixup{SQInteger at,target;};std::vector<Fixup> branches;
        auto emit=[&](SQOpcode op,SQInteger a0=0,SQInteger a1=0,SQInteger a2=0,SQInteger a3=0){code.push_back(SQInstruction(op,a0,a1,a2,a3));};
        SQInteger slots=p->_stacksize;
        if(kind==CALL_ARRAY){
            SQInteger scratch=p->_stacksize;
            if(i._arg0!=255 && i._arg3==3 && i._arg0==i._arg2+2){
                if(scratch+1>SQJitLeafPlan::MAX_SCALAR_SLOTS)return false;
                slots=scratch+1;
            }
            for(SQInteger ip=0;ip<p->_ninstructions;++ip){
                offsets[ip]=code.size();
                if(ip==prepare){emit(_OP_LINE);continue;}
                if(ip!=call){if(analysis.facts[ip].target>=0)branches.push_back({(SQInteger)code.size(),analysis.facts[ip].target});code.push_back(p->_instructions[ip]);continue;}
                if(i._arg0!=255){
                    if(i._arg3==3){
                        SQInteger fillreg=i._arg2+2;
                        if(i._arg0==fillreg){emit(_OP_MOVE,scratch,fillreg);fillreg=scratch;}
                        emit(_OP_NEWOBJ,i._arg0,arr_len,0,NOT_ARRAY);
                        for(SQInteger k=0;k<arr_len;++k)emit(_OP_APPENDARRAY,i._arg0,fillreg,AAT_STACK);
                    }else{
                        SQInteger null_lit=lit(SQObjectPtr());
                        emit(_OP_NEWOBJ,i._arg0,arr_len,0,NOT_ARRAY);
                        for(SQInteger k=0;k<arr_len;++k)emit(_OP_APPENDARRAY,i._arg0,null_lit,AAT_LITERAL);
                    }
                }else emit(_OP_LINE);
            }
        }else{
            SQSlotSet busy=analysis.live_in[call]|analysis.facts[call].reads|analysis.facts[call].writes;
            SQInteger max_body_stack=0;
            if(kind==CALL_METHOD){
                for(auto *c:arm_callees)max_body_stack=std::max<SQInteger>(max_body_stack,c->_function->_stacksize);
            }else if(callee){
                max_body_stack=callee->_function->_stacksize;
            }else{
                max_body_stack=1;
            }
            SQInteger extent=max_body_stack+3; // +keyreg, +valuereg, +cmpreg
            SQInteger base=p->_nparameters;
            for(;;++base){
                if(base+extent>SQJitLeafPlan::MAX_SCALAR_SLOTS)return false;
                bool available=true;for(SQInteger n=0;n<extent;++n)if(busy.test(base+n)){available=false;break;}
                if(available)break;
            }
            slots=std::max<SQInteger>(p->_stacksize,base+extent);
            SQInteger keyreg=base+max_body_stack,valuereg=keyreg+1,cmpreg=valuereg+1;
            auto inline_body=[&](SQClosure *body_closure,SQInteger concrete_klass,bool is_ctor,std::vector<SQInteger> &out_returns)->bool {
                auto body=body_closure->_function;
                auto caller=callers.find(call);
                if(caller!=callers.end() && caller->second==body)return false;
                SQBytecodeAnalysis ba;if(!ba.Build(body->_instructions,body->_ninstructions,body->_stacksize))return false;
                std::vector<SQInteger> lm(body->_nliterals);
                for(SQInteger n=0;n<body->_nliterals;++n)lm[n]=lit(body->_literals[n]);
                // Pre-validate PREPCALLK and GETBASE inside body.
                const auto &cl_obj=_weakref(bindings[concrete_klass].target)->_obj;
                if(sq_type(cl_obj)!=OT_CLASS)return false;
                auto concrete_c=_class(cl_obj);
                SQInteger base_klass=-1;
                std::vector<SQInteger> inner_offsets(body->_ninstructions,0);
                std::vector<Fixup> inner_branches;
                for(SQInteger at=0;at<body->_ninstructions;++at){
                    inner_offsets[at]=code.size();
                    auto op=body->_instructions[at];
                    if(op.op==_OP_GETBASE){
                        if(!body_closure->_base)return false;
                        if(base_klass<0){
                            base_klass=find_or_bind(body_closure->_base,SQObjectPtr());
                            if(base_klass<0)return false;
                        }
                        if(at+1<body->_ninstructions && !ba.leaders[at+1] &&
                           body->_instructions[at+1].op==_OP_GETK && body->_instructions[at+1]._arg2==op._arg0){
                            const auto &next=body->_instructions[at+1];
                            if(next._arg0!=op._arg0 && at+2<body->_ninstructions && ba.live_in[at+2].test(op._arg0))return false;
                            if(sq_type(body->_literals[next._arg1])!=OT_STRING)return false;
                            emit(_OP_LINE);
                            inner_offsets[at+1]=code.size();
                            emit(SQJIT_OP_BASE_METHOD,next._arg0+base,base_klass,lm[next._arg1]);
                            ++at;continue;
                        }
                        if(at+2<body->_ninstructions && !ba.leaders[at+1] && !ba.leaders[at+2] &&
                           body->_instructions[at+1].op==_OP_LOAD && body->_instructions[at+2].op==_OP_GET){
                            const auto &ld=body->_instructions[at+1];
                            const auto &gt=body->_instructions[at+2];
                            if(ld._arg0!=op._arg0 && gt._arg1==op._arg0 && gt._arg2==ld._arg0 &&
                               sq_type(body->_literals[ld._arg1])==OT_STRING){
                                bool ok_dead=true;
                                if(at+3<body->_ninstructions){
                                    if(gt._arg0!=op._arg0 && ba.live_in[at+3].test(op._arg0))ok_dead=false;
                                    if(gt._arg0!=ld._arg0 && ba.live_in[at+3].test(ld._arg0))ok_dead=false;
                                }
                                if(ok_dead){
                                    emit(_OP_LINE);
                                    inner_offsets[at+1]=code.size();emit(_OP_LINE);
                                    inner_offsets[at+2]=code.size();emit(SQJIT_OP_BASE_METHOD,gt._arg0+base,base_klass,lm[ld._arg1]);
                                    at+=2;continue;
                                }
                            }
                        }
                        return false;
                    }
                    if(op.op==_OP_RETURN){
                        if(!is_ctor && i._arg0!=255){if(op._arg0==255)emit(_OP_LOADNULLS,i._arg0,1);else emit(_OP_MOVE,i._arg0,base+op._arg1);}
                        out_returns.push_back(code.size());emit(_OP_JMP);continue;
                    }
                    SQInteger target;if(sq_bytecode_branch_target(op,at,target))inner_branches.push_back({(SQInteger)code.size(),target});
                    switch(op.op){
                    case _OP_LINE:case _OP_JMP:break;
                    case _OP_PREPCALL:
                    case _OP_PREPCALLK:{
                        SQInteger klit=op.op==_OP_PREPCALLK?op._arg1:key_literal(body,ba,at,op._arg1);
                        if(klit<0 || klit>=body->_nliterals || sq_type(body->_literals[klit])!=OT_STRING)return false;
                        op.op=_OP_PREPCALLK;
                        if(op._arg2!=0){
                            op._arg0+=base;op._arg1=lm[klit];op._arg2+=base;op._arg3+=base;
                        }else{
                            const auto &mkey=body->_literals[klit];
                            auto midx=concrete_c->_members->GetRawSlot(mkey);
                            if(midx && _ismethod(*midx)){
                                op._arg0+=base;op._arg1=lm[klit];op._arg2=base;op._arg3+=base;
                            }else{
                                SQObjectPtr rtarget;
                                if(midx || !body_closure->_root || !same(body_closure->_root->_obj,entry[0]) ||
                                   sq_type(concrete_c->_metamethods[MT_GET])!=OT_NULL ||
                                   _table(p->_sharedstate->_instance_default_delegate)->Get(mkey,rtarget) ||
                                   !_table(entry[0])->GetRaw(mkey,rtarget))return false;
                                bool valid_root=(sq_type(rtarget)==OT_CLASS) ||
                                    (sq_type(rtarget)==OT_NATIVECLOSURE && !_nativeclosure(rtarget)->_env && sq_nativeclosure_is_base_array(_nativeclosure(rtarget)));
                                if(!valid_root)return false;
                                bool dup=false;
                                for(size_t rk=0;rk<bindings[concrete_klass].root_keys.size();++rk)
                                    if(same(bindings[concrete_klass].root_keys[rk],mkey) && same(_weakref(bindings[concrete_klass].root_methods[rk])->_obj,SQObjectPtr(body_closure))){dup=true;break;}
                                if(!dup){
                                    bindings[concrete_klass].root_keys.push_back(mkey);
                                    bindings[concrete_klass].root_methods.push_back(SQObjectPtr(body_closure->GetWeakRef(OT_CLOSURE)));
                                }
                                op._arg0+=base;op._arg1=lm[klit];op._arg2=0;op._arg3+=base;
                            }
                        }
                        break;
                    }
                    case _OP_TAILCALL:case _OP_CALL:op.op=_OP_CALL;if(op._arg0!=255)op._arg0+=base;op._arg1+=base;op._arg2+=base;break;
                    case _OP_LOAD:op._arg0+=base;op._arg1=lm[op._arg1];break;
                    case _OP_DLOAD:op._arg0+=base;op._arg2+=base;op._arg1=lm[op._arg1];if(lm[op._arg3]>255)return false;op._arg3=lm[op._arg3];break;
                    case _OP_LOADINT:case _OP_LOADFLOAT:case _OP_LOADBOOL:case _OP_LOADNULLS:case _OP_NEWOBJ:op._arg0+=base;break;
                    case _OP_MOVE:case _OP_NEG:case _OP_BWNOT:case _OP_NOT:op._arg0+=base;op._arg1+=base;break;
                    case _OP_DMOVE:op._arg0+=base;op._arg1+=base;op._arg2+=base;op._arg3+=base;break;
                    case _OP_GET:op._arg0+=base;op._arg1+=base;op._arg2+=base;break;
                    case _OP_GETK:op._arg0+=base;op._arg1=lm[op._arg1];op._arg2+=base;break;
                    case _OP_SET:if(op._arg0!=255)op._arg0+=base;op._arg1+=base;op._arg2+=base;op._arg3+=base;break;
                    case _OP_APPENDARRAY:op._arg0+=base;if(op._arg2==AAT_STACK)op._arg1+=base;else if(op._arg2==AAT_LITERAL)op._arg1=lm[op._arg1];break;
                    case _OP_EQ:case _OP_NE:op._arg0+=base;op._arg2+=base;op._arg1=op._arg3?lm[op._arg1]:op._arg1+base;break;
                    case _OP_JZ:case _OP_THROW:op._arg0+=base;break;
                    case _OP_JCMP:case _OP_AND:case _OP_OR:op._arg0+=base;op._arg2+=base;break;
                    case _OP_INCL:case _OP_PINCL:if(op._arg0!=255)op._arg0+=base;op._arg1+=base;break;
                    default:op._arg0+=base;op._arg1+=base;op._arg2+=base;break;
                    }
                    if(SQJIT_HAS_X64_NATIVE && op.op==_OP_CALL)next_callers[code.size()]=body;
                    code.push_back(op);
                }
                for(auto b:inner_branches)code[b.at]._arg1=inner_offsets[b.target]-b.at-1;
                return true;
            };
            for(SQInteger ip=0;ip<p->_ninstructions;++ip){
                offsets[ip]=code.size();
                if(ip==prepare){
                    if(kind==CALL_METHOD && prep._arg3!=prep._arg2)emit(_OP_MOVE,prep._arg3,prep._arg2);
                    else emit(_OP_LINE);
                    continue;
                }
                if(ip!=call){
                    if(analysis.facts[ip].target>=0)branches.push_back({(SQInteger)code.size(),analysis.facts[ip].target});
                    code.push_back(p->_instructions[ip]);continue;
                }
                if(kind==CALL_METHOD){
                    std::vector<SQInteger> done;
                    for(size_t a=0;a<arm_klasses.size();++a){
                        SQInteger ak=arm_klasses[a];
                        emit(SQJIT_OP_CLASS_IS,cmpreg,ak,i._arg2);
                        SQInteger jz_at=code.size();emit(_OP_JZ,cmpreg,0);
                        emit(SQJIT_OP_CLASS_GUARD,i._arg2,ak);
                        for(SQInteger n=0;n<i._arg3;++n)emit(_OP_MOVE,base+n,i._arg2+n);
                        if(!inline_body(arm_callees[a],ak,false,done))return false;
                        done.push_back(code.size());emit(_OP_JMP,0,0);
                        code[jz_at]._arg1=code.size()-jz_at-1;
                    }
                    // Residual fallback if later inlining introduces additional classes for this receiver.
                    emit(_OP_PREPCALLK,prep._arg0,call_key_lit,i._arg2,prep._arg3);
                    auto caller=callers.find(call);
                    if(caller!=callers.end())next_callers[code.size()]=caller->second;
                    emit(_OP_CALL,i._arg0,i._arg1,i._arg2,i._arg3);
                    for(auto at:done){
                        code[at]._arg1=code.size()-at-1;
                        if(code[at]._arg1==0)code[at]=SQInstruction(_OP_LINE,0,0,0,0);
                    }
                }else{
                    bool construct=(kind==CALL_CTOR);
                    bool metacall=(kind==CALL_META);
                    if(!construct){
                        SQInteger guard_reg=(kind==CALL_META_GET && i.op==_OP_GETK)?i._arg2:
                                            (kind==CALL_META_GET || kind==CALL_META_SET)?i._arg1:i._arg2;
                        emit(SQJIT_OP_CLASS_GUARD,guard_reg,klass);
                    }
                    if(metacall){emit(_OP_MOVE,base,i._arg2);emit(_OP_MOVE,base+1,i._arg1);}
                    else if(kind==CALL_META_GET){
                        emit(_OP_MOVE,base,i.op==_OP_GETK?i._arg2:i._arg1);
                        if(i.op==_OP_GETK)emit(_OP_LOAD,base+1,i._arg1);
                        else emit(_OP_MOVE,base+1,i._arg2);
                    }
                    else if(kind==CALL_META_SET){
                        emit(_OP_MOVE,base,i._arg1);
                        emit(_OP_MOVE,base+1,i._arg2);
                        emit(_OP_MOVE,base+2,i._arg3);
                    }
                    else for(SQInteger n=construct?1:0;n<i._arg3;++n)emit(_OP_MOVE,base+n,i._arg2+n);
                    if(construct){
                        emit(SQJIT_OP_INSTANCE,base,klass);
                        const auto &b=bindings[klass];
                        for(size_t n=0;n<b.fields.size();++n){emit(_OP_LOAD,keyreg,lit(b.fields[n]));emit(_OP_LOAD,valuereg,lit(b.defaults[n]));emit(_OP_NEWSLOT,255,base,keyreg,valuereg);}
                    }
                    std::vector<SQInteger> returns;
                    if(callee){
                        if(!inline_body(callee,klass,construct,returns))return false;
                    }
                    for(auto at:returns){
                        code[at]._arg1=code.size()-at-1;
                        if(code[at]._arg1==0)code[at]=SQInstruction(_OP_LINE,0,0,0,0);
                    }
                    if(construct && i._arg0!=255)emit(_OP_MOVE,i._arg0,base);
                }
            }
        }
        if(code.size()>4096)return false;
        for(const auto &caller:callers)
            if(caller.first!=call)next_callers[offsets[caller.first]]=caller.second;
        callers.swap(next_callers);
        for(auto b:branches)code[b.at]._arg1=offsets[b.target]-b.at-1;
        std::vector<SQInteger> touches;
        for(auto ip:temporary_writes){
            if(ip<0 || ip>=p->_ninstructions)return false;
            touches.push_back(offsets[ip]);
        }
        if(prepare>=0)touches.push_back(offsets[prepare]);
        if(kind==CALL_META_GET)touches.push_back(offsets[call]);
        auto result=SQFunctionProto::Create(p->_sharedstate,code.size(),literals.size(),p->_nparameters,0,0,0,0,0);if(!result)return false;
        result->_stacksize=slots;result->_bgenerator=false;result->_varparams=0;result->_name=p->_name;result->_sourcename=p->_sourcename;
        std::copy(code.begin(),code.end(),result->_instructions);std::copy(literals.begin(),literals.end(),result->_literals);
        lowered=SQObjectPtr(result);p=result;temporary_writes=std::move(touches);expanded=true;
    }
    return false;
}
SQFunctionProto *SQJitObjectInlinePlan::Lowered() const {return sq_type(lowered)==OT_FUNCPROTO?_funcproto(lowered):nullptr;}
