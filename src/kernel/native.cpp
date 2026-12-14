#include "native.h"
#include <algorithm>
#include <array>
#include <map>
#include <numeric>
#include <tuple>
#include <utility>
#include "math.h"
#include "floating_state.h"
#include <cstring>
#include <cstdlib>
#include <climits>
#include <cerrno>
#include <cstddef>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace sqkernel {
class Executable {
    void *memory = nullptr;
    size_t length = 0;
public:
    bool floating;
    explicit Executable(const std::vector<unsigned char> &bytes,bool floating):floating(floating) {
        length=bytes.size();
#ifdef _WIN32
        memory=VirtualAlloc(nullptr,length,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE);
        if(!memory) throw std::runtime_error("kernel executable allocation failed");
        memcpy(memory,bytes.data(),length);
        DWORD old;
        if(!VirtualProtect(memory,length,PAGE_EXECUTE_READ,&old) || !FlushInstructionCache(GetCurrentProcess(),memory,length)) {
            VirtualFree(memory,0,MEM_RELEASE); memory=nullptr;
            throw std::runtime_error("kernel executable protection failed");
        }
#else
        memory=mmap(nullptr,length,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
        if(memory==MAP_FAILED) { memory=nullptr; throw std::runtime_error("kernel executable allocation failed"); }
        memcpy(memory,bytes.data(),length);
        __builtin___clear_cache((char*)memory,(char*)memory+length);
        if(mprotect(memory,length,PROT_READ|PROT_EXEC)!=0) {
            munmap(memory,length); memory=nullptr;
            throw std::runtime_error("kernel executable protection failed");
        }
#endif
    }
    ~Executable() {
#ifdef _WIN32
        if(memory) VirtualFree(memory,0,MEM_RELEASE);
#else
        if(memory) munmap(memory,length);
#endif
    }
    Executable(const Executable &)=delete;
    Executable &operator=(const Executable &)=delete;
    PreparedCall prepared() const { return {(int(*)(Call*))memory,floating}; }
};
bool supported() {
#if (defined(__x86_64__) || defined(_M_X64)) && (defined(_WIN32) || defined(__unix__)) || (defined(__aarch64__) && defined(__linux__))
    return true;
#else
    return false;
#endif
}
const char *backend_name() { return "native"; }
namespace native {
static_assert(sizeof(void*)==8 && offsetof(Call,error_function)==offsetof(Call,error_line)+4,
              "kernel emitters pack both error fields into a single word");
namespace {
int output(const Instruction &i) { return i.op==Op::Store ? -1 : i.dst; }
template<class F> void operands(const Function &f,const Instruction &i, F visit) {
    if(i.a>=0) visit(i.a);
    if(i.b>=0) visit(i.b);
    if(i.op==Op::Store) visit(i.dst);
    if(i.op==Op::Call) for(int a:f.calls[i.immediate].arguments) visit(a);
}
bool needsCall(const Instruction &i) {
    if(i.op!=Op::Math) return i.op==Op::Call;
    const auto &spec=math_builtin(i.immediate);
    if(spec.binary==math_fmin || spec.binary==math_fmax) return false;
    return spec.unary!=math_sqrt && spec.unary!=math_fabs && !roundingInstruction(i.immediate);
}
bool comparison(Op op) { return op>=Op::Eq && op<=Op::Ge; }
// Keep domain errors, special results and library routines with other
// observable effects at runtime. Do not reassociate any expressions.
bool foldFloating(const Instruction &i,uint64_t lhs,uint64_t rhs,uint64_t &bits) {
    double a,b,value;
    memcpy(&a,&lhs,sizeof(a));
    memcpy(&b,&rhs,sizeof(b));
    if(!std::isfinite(a) || !std::isfinite(b)) return false;
    switch(i.op) {
    case Op::Add:value=a+b;break;
    case Op::Sub:value=a-b;break;
    case Op::Mul:value=a*b;break;
    case Op::Div:if(b==0) return false;value=a/b;break;
    case Op::Math: {
        auto fn=math_builtin(i.immediate).unary;
        if(fn!=math_sin && fn!=math_cos && fn!=math_fabs && fn!=math_floor &&
           fn!=math_ceil && fn!=math_trunc && fn!=math_round && !(fn==math_sqrt && a>=0))
            return false;
        int saved=errno;
        errno=0;
        value=fn(a);
        int error=errno;
        errno=saved;
        if(error) return false;
        break;
    }
    default:return false;
    }
    if(!std::isfinite(value)) return false;
    memcpy(&bits,&value,sizeof(value));
    return true;
}
bool canDiscard(const Instruction &i) {
    // A checked arithmetic operation can fail even when its result is dead.
    return i.op!=Op::Rem && !(i.op==Op::Div && i.type==Type::I64) && i.op!=Op::Math && i.op!=Op::Call;
}
}

Plan::Plan(Function function) : f(std::move(function)),loc(f.slots),
    skip(f.code.size()),fused(f.code.size()),fastDivide(f.code.size()),loops(f.code.size()),selections(f.code.size()),displacement(f.code.size()),scanOffset(f.code.size(),-1),targets(f.code.size()+1) {
    for(const auto &r:f.local_storage)
        for(size_t n=0;n<r.cells;++n) storage.set(r.first+n);
    for(const auto &i:f.code) {
        if(i.op==Op::Jump || i.op==Op::JumpFalse) targets.at(i.immediate)=true;
        if(i.op==Op::Tick) ticks=true;
    }
    threadBranches();
    simplify();
    specializeCycles();
    promoteLocals();
    for(const auto &i:f.code) if(needsCall(i)) calls=true;
    proveBounds();
}

// A short cycle of local array indices can prevent promotion of an entire
// array. Expand one period of a straight-line loop, substituting the known
// residues in each copy. Keep every original tick, condition and checked
// operation, so the last period can end after any number of iterations.
void Plan::specializeCycles() {
    const auto &code=f.code;
    if(f.local_storage.empty() || code.size()>512 || f.slots>384) return;
    size_t head=code.size(),end=0;
    unsigned period=0;
    Slots local;
    for(size_t pc=0;pc<code.size();++pc) {
        const auto &i=code[pc];
        if(i.op==Op::LocalAddress) local.set(i.dst);
        if(i.op==Op::Tick) {
            if(head!=code.size()) return;
            head=pc;
        }
        if(i.op==Op::Jump && i.immediate==head) end=pc;
    }
    if(!head || end<=head+3 || target(head-1)) return;
    const auto &init=code[head-1];
    if(init.op!=Op::Copy || !constant(init.a) || loc[init.a].bits) return;
    int index=init.dst;
    size_t branch=0;
    for(size_t pc=0;pc<code.size();++pc) {
        const auto &i=code[pc];
        if(pc<=head || pc>=end) {
            if((i.op==Op::Jump || i.op==Op::JumpFalse) && pc!=end &&
               i.immediate>=head && i.immediate<=end) return;
            continue;
        }
        if(i.op==Op::Jump || i.op==Op::Return || i.op==Op::Call || i.op==Op::LocalAddress) return;
        if(output(i)==index && pc!=end-1) return;
        if(i.op==Op::JumpFalse) {
            const auto &cmp=code[pc-1];
            if(branch || i.immediate!=end+1 || cmp.op!=Op::Lt || cmp.type!=Type::I64 ||
               cmp.a!=index || cmp.dst!=i.a) return;
            branch=pc;
        }
        if(i.op==Op::Rem && i.a==index && constant(i.b) &&
           loc[i.b].bits>=2 && loc[i.b].bits<=4) period=(unsigned)loc[i.b].bits;
    }
    if(!branch || !period || code[end-1].op!=Op::Copy || code[end-1].dst!=index) return;
    // Per-copy values are either exact, the loop counter plus one, or
    // unknown. The strict signed test proves that counter+1 cannot wrap.
    const size_t span=end-head,extra=(period-1)*span;
    std::vector<Instruction> expanded;
    std::vector<bool> omitted;
    std::map<uint64_t,int> literals;
    unsigned accesses=0;
    for(unsigned lane=0;lane<period;++lane) {
        Slots known,next;
        std::vector<uint64_t> value(f.slots);
        for(int s=0;s<f.slots;++s) if(constant(s)) {known.set(s);value[s]=loc[s].bits;}
        auto literal=[&](uint64_t bits) {
            return literals.emplace(bits,f.slots+(int)literals.size()).first->second;
        };
        for(size_t pc=head;pc<end;++pc) {
            auto i=code[pc];
            bool omit=skip[pc];
            if(pc==branch) i.immediate+=extra;
            if(pc>branch && (i.op==Op::Load || i.op==Op::Store) && local[i.a] &&
               !constant(i.b) && known[i.b]) {
                i.b=literal(value[i.b]);
                ++accesses;
            }
            if(pc>branch && i.op==Op::Bounds && i.b<0 && known[i.a] && value[i.a]<i.immediate)
                omit=true;
            if(output(i)>=0 && !constant(i.dst)) {
                bool exact=false,increment=false;
                uint64_t bits=0;
                if(i.op==Op::Copy) {
                    exact=known[i.a];bits=value[i.a];increment=next[i.a];
                } else if(i.type==Type::I64 && (i.op==Op::Add || i.op==Op::Sub || i.op==Op::Mul)) {
                    exact=known[i.a] && known[i.b];
                    auto a=value[i.a],b=value[i.b];
                    bits=i.op==Op::Add?a+b:i.op==Op::Sub?a-b:a*b;
                    increment=pc>branch && i.op==Op::Add && i.a==index && known[i.b] && b==1;
                } else if(pc>branch && i.op==Op::Rem && known[i.b] && value[i.b]==period &&
                          (i.a==index || next[i.a] || (known[i.a] && value[i.a]<=INT64_MAX))) {
                    bits=(i.a==index?lane:next[i.a]?lane+1:value[i.a])%period;
                    exact=true;
                    i={Op::Copy,Type::I64,i.dst,literal(bits),-1,0,i.line,i.function};
                }
                known[i.dst]=exact;next[i.dst]=increment;value[i.dst]=bits;
            }
            expanded.push_back(i);
            omitted.push_back(omit);
        }
        if(!next[index]) return;
    }
    if(!accesses || f.slots+literals.size()>MaxSlots) return;
    loc.resize(f.slots+literals.size());
    for(auto &slot:literals) {loc[slot.second].constant=true;loc[slot.second].bits=slot.first;}
    f.slots=(int)loc.size();
    f.slot_types.resize(f.slots,Type::I64);
    for(auto &i:f.code) if((i.op==Op::Jump || i.op==Op::JumpFalse) && i.immediate>end)
        i.immediate+=extra;
    f.code.erase(f.code.begin()+head,f.code.begin()+end);
    f.code.insert(f.code.begin()+head,expanded.begin(),expanded.end());
    skip.erase(skip.begin()+head,skip.begin()+end);
    skip.insert(skip.begin()+head,omitted.begin(),omitted.end());
    const size_t size=f.code.size();
    fused.resize(size);fastDivide.resize(size);loops.resize(size);selections.resize(size);
    displacement.resize(size);scanOffset.resize(size,-1);
    targets.insert(targets.begin()+end,extra,false);
}

// Replace a private object or array with individual mutable slots when
// every access is to a known cell. Inlining can introduce copies of the
// pointer. Keep the entire allocation if any alias escapes or is indexed
// dynamically. A local declared inside a loop is zeroed on every entry.
void Plan::promoteLocals() {
    if(f.local_storage.empty()) return;
    std::vector<int> base(f.slots,-1),writes(f.slots);
    std::vector<size_t> cells(f.slots);
    std::vector<Type> types(f.slots,Type::Void);
    for(const auto &r:f.local_storage) cells[r.first]=r.cells;
    for(size_t a=0;a<f.argument_slots();++a) ++writes[a];
    for(const auto &i:f.code) if(output(i)>=0) ++writes[i.dst];
    for(const auto &i:f.code) {
        if(i.op==Op::LocalAddress) {
            if(writes[i.dst]==1) base[i.dst]=(int)i.immediate;
            else cells[i.immediate]=0;
        } else if(i.op==Op::Copy && writes[i.dst]==1) base[i.dst]=base[i.a];
    }
    for(const auto &i:f.code) {
        operands(f,i,[&](int s) {
            int b=base[s];
            if(b<0 || !cells[b]) return;
            if(i.op==Op::Copy && base[i.dst]==b) return;
            if((i.op!=Op::Load && i.op!=Op::Store) || i.a!=s || !constant(i.b) ||
               loc[i.b].bits>=cells[b]) {
                cells[b]=0;
                return;
            }
            Type &type=types[b+loc[i.b].bits];
            if(type!=Type::Void && type!=i.type) cells[b]=0;
            type=i.type;
        });
    }
    auto &regions=f.local_storage;
    regions.erase(std::remove_if(regions.begin(),regions.end(),[&](const LocalStorage &r) {
        if(!cells[r.first]) return false;
        for(size_t j=0;j<r.cells;++j) {
            int s=r.first+(int)j;
            storage.reset(s);
            if(types[s]!=Type::Void) f.slot_types[s]=types[s];
        }
        return true;
    }),regions.end());
    for(auto &i:f.code) {
        if(i.op==Op::Constant) i.type=f.slot_types[i.dst];
        if(i.op!=Op::Load && i.op!=Op::Store) continue;
        int b=base[i.a];
        if(b<0 || !cells[b]) continue;
        int cell=b+(int)loc[i.b].bits;
        bool load=i.op==Op::Load;
        i={Op::Copy,i.type,load?i.dst:cell,load?cell:i.dst,-1,0,i.line,i.function};
    }
}

// Lower short-circuit conditions directly to their final guard or false
// destination. An intermediate assignment can only be bypassed when the
// false path cannot observe it. Keep the original require's diagnostic.
void Plan::threadBranches() {
    const size_t size=f.code.size();
    std::vector<Slots> live(size+1);
    bool changed;
    do {
        changed=false;
        for(size_t pc=size;pc--;) {
            const auto &i=f.code[pc];
            Slots in=i.op==Op::Return?Slots{}:i.op==Op::Jump?live[i.immediate]:live[pc+1];
            if(i.op==Op::JumpFalse) in|=live[i.immediate];
            if(output(i)>=0) in.reset(i.dst);
            operands(f,i,[&](int s){in.set(s);});
            if(in!=live[pc]) {live[pc]=in;changed=true;}
        }
    } while(changed);
    for(size_t pc=size;pc--;) {
        auto &i=f.code[pc];
        if(i.op!=Op::JumpFalse || !pc || target(pc) || i.immediate<=pc || i.immediate>=size) continue;
        const auto &copy=f.code[pc-1];
        if(copy.op!=Op::Copy || copy.a!=i.a) continue;
        size_t j=i.immediate;
        int bypass=-1;
        if(f.code[j].op==Op::Copy && f.code[j].a==copy.dst) bypass=f.code[j++].dst;
        if(j>=size || f.code[j].a!=copy.dst) continue;
        const auto &guard=f.code[j];
        if(guard.op==Op::Require) {
            int condition=i.a;
            i=guard;
            i.a=condition;
        } else if(guard.op==Op::JumpFalse && (bypass<0 || !live[guard.immediate][bypass])) {
            i.immediate=guard.immediate;
        }
    }
    std::fill(targets.begin(),targets.end(),false);
    for(size_t pc=0;pc<size;++pc) {
        auto &i=f.code[pc];
        if(i.op!=Op::Jump && i.op!=Op::JumpFalse) continue;
        if(i.op==Op::Jump && i.immediate==pc+1) {skip[pc]=true;continue;}
        targets[i.immediate]=true;
    }
}

void Plan::simplify() {
    // Value numbers are local to a straight-line path. A conditional exit
    // does not invalidate facts on its fallthrough, but a join always does.
    using Key=std::tuple<Op,Type,int,int,uint64_t>;
    std::map<Key,int> values,loads;
    std::vector<int> id(f.slots), representative;
    // A cell address depends on the low 61 bits of its index. Track
    // constant displacements from a common index value, including wrap.
    using Address=std::pair<int,uint64_t>;
    std::vector<Address> address;
    auto distinct=[&](int x,int y) {
        return address[x].first==address[y].first &&
               ((address[x].second-address[y].second)<<3)!=0;
    };
    auto reset=[&] {
        values.clear(); loads.clear();
        std::iota(id.begin(),id.end(),0);
        representative=id;
        address.clear();
        for(int s:id) address.emplace_back(s,0);
    };
    auto resolve=[&](int s) {
        if(s<0) return s;
        int src=representative[id[s]];
        return id[src]==id[s] ? src : s;
    };
    std::vector<int> writes(f.slots);
    for(size_t s=0;s<f.argument_slots();++s) ++writes[s];
    for(auto &i:f.code) if(output(i)>=0) ++writes[i.dst];
    for(size_t pc=0;pc<f.code.size();++pc) {
        auto &i=f.code[pc];
        if(pc==0 || targets[pc] || (!skip[pc-1] && f.code[pc-1].op==Op::Jump) || f.code[pc-1].op==Op::Return) reset();
        i.a=resolve(i.a); i.b=resolve(i.b);
        if(i.op==Op::Call) {
            for(int &arg:f.calls[i.immediate].arguments) arg=resolve(arg);
            loads.clear();
            if(i.dst>=0) {
                id[i.dst]=(int)representative.size();
                representative.push_back(i.dst);
                address.emplace_back(id[i.dst],0);
            }
            continue;
        }
        if(i.op==Op::Store) {
            i.dst=resolve(i.dst);
            // Separate parameters may alias. Only retain cells proven
            // disjoint on the same pointer, never cached byte loads.
            for(auto it=loads.begin();it!=loads.end();) {
                const auto &k=it->first;
                if(std::get<0>(k)==Op::Load && std::get<2>(k)==id[i.a] &&
                   distinct(std::get<3>(k),id[i.b])) ++it;
                else it=loads.erase(it);
            }
            loads[{Op::Load,i.type,id[i.a],id[i.b],0}]=id[i.dst];
            continue;
        }
        Key key{i.op,i.type,i.a<0?-1:id[i.a],i.b<0?-1:id[i.b],i.immediate};
        if(i.op==Op::Bounds) {
            if(!values.emplace(key,-1).second ||
                (i.b<0 && constant(i.a) && loc[i.a].bits<i.immediate)) skip[pc]=true;
            continue;
        }
        int dst=output(i);
        if(dst<0) continue;
        if(storage[dst]) { loads.clear(); continue; }
        if(i.type==Type::F64 && (i.op==Op::Math || (i.op>=Op::Add && i.op<=Op::Div)) &&
           constant(i.a) && (i.b<0 || constant(i.b))) {
            uint64_t bits;
            if(foldFloating(i,loc[i.a].bits,i.b<0?0:loc[i.b].bits,bits)) {
                i={Op::Constant,i.type,dst,-1,-1,bits,i.line,i.function};
                key={i.op,i.type,-1,-1,bits};
            }
        }
        if(i.op==Op::Neg && constant(i.a)) {
            uint64_t bits=loc[i.a].bits;
            i={Op::Constant,i.type,dst,-1,-1,i.type==Type::F64?bits^(uint64_t(1)<<63):0-bits,i.line,i.function};
            key={i.op,i.type,-1,-1,i.immediate};
        }
        // Flattened field offsets contain expressions such as 0 * stride
        // + field. Use unsigned arithmetic for the language's i64 wrap.
        if(i.type==Type::I64 && (i.op==Op::Add || i.op==Op::Sub || i.op==Op::Mul) &&
           constant(i.a) && constant(i.b)) {
            uint64_t a=loc[i.a].bits,b=loc[i.b].bits;
            uint64_t bits=i.op==Op::Add?a+b:i.op==Op::Sub?a-b:a*b;
            i={Op::Constant,i.type,dst,-1,-1,bits,i.line,i.function};
            key={i.op,i.type,-1,-1,bits};
        }
        if(i.op==Op::Copy) {
            id[dst]=id[i.a];
            continue;
        }
        auto &table=(i.op==Op::Load || i.op==Op::LoadByte) ? loads : values;
        auto prior=table.find(key);
        if(prior!=table.end()) {
            int src=representative[prior->second];
            if(id[src]==prior->second) {
                i={Op::Copy,f.slot_types[dst],dst,src,-1,0,i.line,i.function};
                id[dst]=id[src];
                continue;
            }
        }
        id[dst]=(int)representative.size();
        representative.push_back(dst);
        address.emplace_back(id[dst],0);
        if(i.op==Op::Constant && i.type==Type::I64) address.back()={-1,i.immediate};
        if((i.op==Op::Add || i.op==Op::Sub) && i.type==Type::I64 && constant(i.b) && i.a!=dst) {
            auto origin=address[id[i.a]];
            origin.second+=i.op==Op::Add?loc[i.b].bits:0-loc[i.b].bits;
            address.back()=origin;
        }
        table[key]=id[dst];
        if(i.op==Op::Constant && writes[dst]==1) {
            loc[dst].constant=true;
            loc[dst].bits=i.immediate;
            skip[pc]=true;
        }
    }
}

namespace {
// Preserve the full i64 interval for a strict loop test: i < limit implies
// i+1 cannot wrap, even when the upper bound of limit is unknown.
struct Range {
    int64_t lo,hi;
    Range(int64_t lo=INT64_MIN,int64_t hi=INT64_MAX):lo(lo),hi(hi) {}
    bool narrow() const {return lo>=INT32_MIN && hi<=INT32_MAX;}
};
Range arithmetic(Op op,Range a,Range b) {
    if(op==Op::Add && a.lo>=0 && b.lo>=0 && a.hi<=INT64_MAX-b.hi)
        return {a.lo+b.lo,a.hi+b.hi};
    // Products of two signed 32-bit values always fit. For larger values
    // discard the information rather than assuming wrapping is impossible.
    if(!a.narrow() || !b.narrow()) return {};
    int64_t x=a.lo,y=a.hi;
    if(op==Op::Add) return {x+b.lo,y+b.hi};
    if(op==Op::Sub) return {x-b.hi,y-b.lo};
    if(op==Op::Mul) {
        auto bounds=std::minmax({x*b.lo,x*b.hi,y*b.lo,y*b.hi});
        return {bounds.first,bounds.second};
    }
    return {};
}
void restrictTrue(Op op,Range &a,Range &b) {
    if(op==Op::Gt || op==Op::Ge) return restrictTrue(op==Op::Gt?Op::Lt:Op::Le,b,a);
    if(op!=Op::Lt && op!=Op::Le) return;
    int delta=op==Op::Lt;
    if(delta && (b.hi==INT64_MIN || a.lo==INT64_MAX)) return;
    a.hi=std::min(a.hi,b.hi-delta);
    b.lo=std::max(b.lo,a.lo+delta);
    if(a.lo>a.hi || b.lo>b.hi) {a={};b={};}
}
}

void Plan::proveBounds() {
    // Merge incoming intervals at joins. Widen expanding backedges so a
    // counter starting at zero keeps its lower bound but loses its upper
    // bound until the loop condition proves it again on the true path.
    using State=std::vector<Range>;
    const size_t size=f.code.size();
    auto candidate=[&](const Instruction &i) {
        return (i.op==Op::Div || i.op==Op::Rem) && i.type==Type::I64 &&
               constant(i.b) && loc[i.b].bits && loc[i.b].bits<=INT32_MAX;
    };
    if(std::none_of(f.code.begin(),f.code.end(),[&](const Instruction &i){
        return (i.op==Op::Bounds && i.b<0) || candidate(i);
    })) return;
    std::vector<State> incoming(size+1);
    incoming[0].resize(f.slots);
    std::vector<size_t> redundant,divides;
    for(int pass=0;pass<12;++pass) {
        bool changed=false;
        State state(f.slots);
        redundant.clear();
        divides.clear();
        auto merge=[&](size_t pc,bool back) {
            auto &to=incoming[pc];
            if(to.empty()) {to=state;changed|=back;return;}
            for(int s=0;s<f.slots;++s) {
                if(state[s].lo<to[s].lo) {to[s].lo=back?INT64_MIN:state[s].lo;changed|=back;}
                if(state[s].hi>to[s].hi) {to[s].hi=back?INT64_MAX:state[s].hi;changed|=back;}
            }
        };
        const Instruction *cmp=nullptr;
        bool reachable=true;
        for(size_t pc=0;pc<size;++pc) {
            const auto &i=f.code[pc];
            if(target(pc)) {
                cmp=nullptr;
                if(reachable) merge(pc,false);
                state=incoming[pc];
                reachable=!state.empty();
            }
            if(!reachable) continue;
            if(skip[pc] && i.op==Op::Jump) continue;
            if(i.op==Op::Jump || i.op==Op::JumpFalse) merge(i.immediate,i.immediate<=pc);
            if(i.op==Op::Return || i.op==Op::Jump) {reachable=false;cmp=nullptr;continue;}
            if(i.op==Op::JumpFalse || i.op==Op::Require) {
                if(cmp && i.a==cmp->dst) restrictTrue(cmp->op,state[cmp->a],state[cmp->b]);
                cmp=nullptr;
            }
            if(i.op==Op::Bounds && i.b<0 && i.immediate<INT32_MAX) {
                auto &index=state[i.a];
                if(index.lo>=0 && index.hi<(int64_t)i.immediate) redundant.push_back(pc);
                index.lo=std::max<int64_t>(0,index.lo);
                index.hi=std::min(index.hi,(int64_t)i.immediate-1);
                if(index.hi<index.lo) index={};
            }
            if(output(i)<0) continue;
            if(cmp && (i.dst==cmp->a || i.dst==cmp->b || i.dst==cmp->dst)) cmp=nullptr;
            Range value;
            if(i.op==Op::Copy) value=state[i.a];
            if(i.type==Type::I64) {
                if(i.op==Op::Constant) value={(int64_t)i.immediate,(int64_t)i.immediate};
                if(candidate(i) && state[i.a].lo>=0) {
                    divides.push_back(pc);
                    int64_t d=(int64_t)loc[i.b].bits;
                    value={0,i.op==Op::Rem?d-1:state[i.a].hi/d};
                }
                if(i.op==Op::LoadByte) value={0,255};
                if(comparison(i.op) && i.dst!=i.a && i.dst!=i.b) cmp=&i;
                if(i.op==Op::Add || i.op==Op::Sub || i.op==Op::Mul)
                    value=arithmetic(i.op,state[i.a],state[i.b]);
            }
            state[i.dst]=value;
        }
        if(!changed) {
            for(auto pc:redundant) skip[pc]=true;
            for(auto pc:divides) fastDivide[pc]=true;
            return;
        }
    }
    // Unusually complex control flow can exhaust the compile-time budget.
    // Keep every remaining check in that case.
}

// x86 can encode a constant field displacement together with base and
// scaled index. Rewrite before liveness to keep the base index live for
// exactly the accesses that use it, including both sides of a load/store.
void Plan::foldAddresses() {
    struct Offset {int base;int64_t cells;int version;};
    std::vector<Offset> offset(f.slots,{-1,0,0});
    std::vector<int> versions(f.slots);
    for(size_t pc=0;pc<f.code.size();++pc) {
        const auto &i=f.code[pc];
        if(target(pc) || (pc && f.code[pc-1].op==Op::Jump))
            for(auto &v:offset) v.base=-1;
        if(i.op==Op::Load || i.op==Op::Store || i.op==Op::ElementAddress || i.op==Op::LoadByte) {
            auto idx=offset[i.b];
            if(idx.base>=0 && versions[idx.base]==idx.version && !constant(idx.base)) {
                f.code[pc].b=idx.base;
                displacement[pc]=(int)(idx.cells*(i.op==Op::LoadByte?1:8));
            }
        }
        int d=output(i);
        if(d<0) continue;
        offset[d].base=-1;
        if(i.type==Type::I64 && (i.op==Op::Add || i.op==Op::Sub) && constant(i.b)) {
            int64_t c=(int64_t)loc[i.b].bits;
            if(c>=-INT32_MAX/8 && c<=INT32_MAX/8)
                offset[d]={i.a,i.op==Op::Sub?-c:c,versions[i.a]};
        }
        ++versions[d];
    }
}

// A two-way branch containing one integer assignment on each arm can
// select the value with flags from the preceding comparison. For stores,
// demand the same address on both paths and emit just one store. Reject
// secondary entrances, checked operations and observable work on either arm.
void Plan::selectValues() {
    const size_t size=f.code.size();
    std::vector<unsigned> incoming(size+1);
    for(size_t pc=0;pc<size;++pc) {
        auto &i=f.code[pc];
        if(!skip[pc] && (i.op==Op::JumpFalse || i.op==Op::Jump)) ++incoming[i.immediate];
    }
    for(size_t pc=0;pc<size;++pc) {
        const auto &branch=f.code[pc];
        if(skip[pc] || !fused[pc] || branch.op!=Op::JumpFalse || branch.immediate<=pc) continue;
        size_t no=branch.immediate;
        if(incoming[no]!=1) continue;
        auto advance=[&](size_t n) {
            while(n<size && skip[n] && !target(n)) ++n;
            return n;
        };
        size_t t=advance(pc+1);
        if(t>=no || target(t)) continue;
        size_t j=advance(t+1);
        if(j>=no || target(j) || f.code[j].op!=Op::Jump || advance(j+1)!=no) continue;
        size_t end=f.code[j].immediate;
        if(end<=no) continue;
        size_t u=skip[no]?advance(no+1):no;
        if(u>=end || (u!=no && target(u)) || skip[u] || advance(u+1)<end) continue;
        const auto &yes=f.code[t], &alt=f.code[u];
        if(yes.op!=alt.op || yes.type!=Type::I64 || alt.type!=yes.type) continue;
        if(yes.op==Op::Copy) {
            if(yes.dst!=alt.dst) continue;
        } else if(yes.op==Op::Store) {
            if(yes.a!=alt.a || yes.b!=alt.b || displacement[t]!=displacement[u]) continue;
        } else continue;
        selections[pc]={t,u};
        skip[t]=skip[j]=skip[u]=true;
    }
}

// A counted loop can keep a running record pointer in a
// scratch register. All uses of each derived index must be accounted for,
// including offsets recomputed on different paths through the loop.
void Plan::recordWalk(Loop &loop,const Slots &in,const Slots &out,const std::vector<int> &defs) {
    int step=f.code[loop.end-2].dst;
    if(loop.unroll && (defs[step]!=1 || in[step] || out[step])) return;
    int ptr=-1,stride=0;
    std::vector<int> offset(f.slots,-1);
    std::vector<size_t> remove;
    std::vector<std::pair<size_t,int>> access;
    for(size_t pc=loop.body;pc<loop.end-2;++pc) {
        if(skip[pc]) continue;
        const auto &i=f.code[pc];
        if(selections[pc].yes) return;
        if(loop.unroll && output(i)>=0 && !floating(i.dst) &&
           loc[i.dst].reg==loc[loop.index].reg) return;
        if(i.op==Op::Mul && i.a==loop.index && constant(i.b) &&
           loc[i.b].bits>1 && loc[i.b].bits<=64) {
            if(stride && loc[i.b].bits!=(unsigned)stride) return;
            stride=(int)loc[i.b].bits;
            if(defs[i.dst]!=1 || in[i.dst] || out[i.dst]) return;
            offset[i.dst]=0;
            remove.push_back(pc);
        } else if(i.op==Op::Add && offset[i.a]>=0 && constant(i.b) && loc[i.b].bits<(unsigned)stride) {
            if(defs[i.dst]!=1 || in[i.dst] || out[i.dst]) return;
            offset[i.dst]=offset[i.a]+(int)loc[i.b].bits*8;
            if(offset[i.dst]>=stride*8) return;
            remove.push_back(pc);
        } else if(i.op==Op::Load || i.op==Op::Store) {
            // A parallel array indexed by the original counter retains
            // its ordinary addressing. Unrolling would need a lane offset.
            if(!loop.unroll && i.b==loop.index && offset[i.dst]<0) continue;
            if(loop.unroll && i.op==Op::Store && i.dst==loop.index) return;
            if(ptr<0) ptr=i.a;
            if(i.a!=ptr || offset[i.b]<0 || offset[i.dst]>=0) return;
            int64_t off=int64_t(offset[i.b])+displacement[pc];
            if(off<0 || off>=8*stride) return;
            access.push_back({pc,(int)off});
        } else {
            // Only emit operations which leave the pointer scratch register
            // intact. Copies of the index are adjusted for each unrolled lane.
            bool scalar=i.op==Op::Add || i.op==Op::Sub ||
                        (i.type==Type::F64 && (i.op==Op::Neg || i.op==Op::Mul || i.op==Op::Div));
            if(!scalar && !comparison(i.op) && i.op!=Op::Copy && i.op!=Op::Jump && i.op!=Op::JumpFalse) return;
            if((i.a>=0 && offset[i.a]>=0) || (i.b>=0 && offset[i.b]>=0)) return;
            if(loop.unroll && (i.b==loop.index || (i.a==loop.index && i.op!=Op::Copy))) return;
        }
    }
    if(ptr<0 || !in[ptr] || defs[ptr]!=1 || access.size()<2) return;
    for(auto pc:remove) skip[pc]=true;
    for(auto field:access) scanOffset[field.first]=field.second;
    loop.pointer=ptr;
    loop.stride=stride*8;
}

// Within a non-trapping record walk, the first store to a cell can
// supply all subsequent accesses until control flow rejoins. Keep it
// in an unused FP register. Every path that reaches the final store
// must execute the first one, and no path may bypass the final store.
void Plan::cacheFields(const Loop &loop,unsigned volatileFP,const std::vector<Slots> &live,
                       const std::vector<int> &defs,Writebacks &writebacks) {
    if(!loop.stride || loop.unroll || loop.end-loop.body>512) return;
    // recordWalk also permits a parallel unit-stride stream. Its argument
    // might point inside this record, so keep all its stores in order.
    const size_t latch=loop.end-2;
    for(size_t pc=loop.body;pc<latch;++pc) {
        auto op=f.code[pc].op;
        if(!skip[pc] && (op==Op::Load || op==Op::Store) && scanOffset[pc]<0) return;
    }
    for(size_t start=loop.body;start<latch && fpCount<volatileFP && f.slots<MaxSlots;++start) {
        auto &initial=f.code[start];
        int off=scanOffset[start];
        if(off<0 || initial.op!=Op::Store || initial.type!=Type::F64) continue;
        // All branches in a counted body go forward. Flush before the
        // first possible entry from a path that missed the initial store.
        size_t stop=latch;
        for(size_t n=loop.body;n<start;++n) {
            const auto &i=f.code[n];
            if(!skip[n] && (i.op==Op::Jump || i.op==Op::JumpFalse) && i.immediate>start)
                stop=std::min(stop,size_t(i.immediate-1));
        }
        bool safe=true,read=false;
        for(size_t n=start+1;n<stop;++n) {
            if(skip[n]) continue;
            const auto &i=f.code[n];
            if((i.op==Op::Jump || i.op==Op::JumpFalse) && i.immediate>stop) safe=false;
            if(scanOffset[n]==off) {
                if(i.type!=initial.type) safe=false;
                if(i.op==Op::Load) read=true;
            }
        }
        if(!safe || !read) continue;
        int s=f.slots++;
        loc.emplace_back();
        loc.back().reg=fpCount++;
        f.slot_types.push_back(initial.type);
        Instruction store=initial;
        store.dst=s;
        writebacks.emplace(stop,DelayedStore{store,off});
        for(size_t n=start;n<stop;++n) if(scanOffset[n]==off) {
            auto &i=f.code[n];
            bool load=i.op==Op::Load;
            int v=i.dst;
            // Coalesce a load or an adjacent arithmetic producer only if
            // no later update can destroy a still-live copy of its value.
            bool adjacent=!load && n>0 && f.code[n-1].dst==v && f.code[n-1].type==Type::F64 &&
                f.code[n-1].op>=Op::Add && f.code[n-1].op<=Op::Div && !skip[n-1] && !target(n);
            if(!constant(v) && defs[v]==1 && loc[v].reg>=0 && !live[loop.head][v] && !live[stop][v] &&
               ((load && singleUse[v]) || adjacent)) {
                bool share=true;
                for(size_t j=n+1;j<stop;++j)
                    if(scanOffset[j]==off && f.code[j].op==Op::Store && live[j][v]) share=false;
                if(share) loc[v].reg=loc[s].reg;
            }
            i={Op::Copy,i.type,load?i.dst:s,load?s:i.dst,-1,0,i.line,i.function};
            scanOffset[n]=-1;
        }
    }
}

// Recognize checked contiguous transfers after invariant arithmetic has
// been hoisted. Keep the scalar loop intact for partial writes and errors.
bool Plan::transferLoop(size_t head,size_t branch,size_t end,int index,int limit,
                        const std::vector<Slots> &live,const std::vector<int> &defs) {
    const auto &code=f.code;
    auto invariant=[&](int s) {
        return s>=0 && s!=index && (constant(s) || (live[head][s] && loc[s].reg>=0));
    };
    if(end<branch+5 || loc[index].reg<0 || !invariant(limit)) return false;
    const auto &step=code[end-2],&update=code[end-1];
    if(step.op!=Op::Add || step.a!=index || !constant(step.b) || loc[step.b].bits!=1 ||
       update.op!=Op::Copy || update.a!=step.dst || update.dst!=index || !singleUse[step.dst])
        return false;
    // Only the counter may be live out. In particular a load assigned to
    // a variable returned after the loop must not disappear on the fast path.
    for(size_t pc=branch+1;pc<end-1;++pc) {
        if(target(pc)) return false;
        const int s=output(code[pc]);
        if(!skip[pc] && s>=0 && (defs[s]!=1 || s==index || live[head][s] || live[end+1][s]))
            return false;
    }
    size_t pc=branch;
    auto advance=[&] {while(++pc<end-2 && skip[pc]) {}};
    advance();
    auto range=[&](Span &span) {
        int subscript=index;
        if(pc<end-2 && code[pc].op==Op::Add) {
            const auto &add=code[pc];
            if(add.a!=index && add.b!=index) return -1;
            span.offset=add.a==index?add.b:add.a;
            if(!invariant(span.offset) || constant(span.offset)) return -1;
            subscript=add.dst;
            advance();
        }
        if(pc>=end-2 || code[pc].op!=Op::Bounds || code[pc].a!=subscript ||
           !invariant(code[pc].b) || loc[code[pc].b].reg<0) return -1;
        span.length=code[pc].b;
        advance();
        return subscript;
    };
    Transfer t{{-1,-1,-1},{-1,-1,-1},index,limit,-1,end+1,live[end+1][index]};
    int dst=range(t.dst);
    if(dst<0 || pc>=end-2) return false;
    int loaded=-1;
    if(code[pc].op!=Op::Store) {
        int src=range(t.src);
        if(src<0 || pc>=end-2 || code[pc].op!=Op::Load || code[pc].b!=src ||
           displacement[pc] || !invariant(code[pc].a) || !singleUse[code[pc].dst]) return false;
        t.src.base=code[pc].a;
        loaded=code[pc].dst;
        advance();
    }
    if(pc>=end-2 || code[pc].op!=Op::Store || code[pc].b!=dst || displacement[pc] ||
       !invariant(code[pc].a)) return false;
    t.dst.base=code[pc].a;
    t.value=code[pc].dst;
    if(loaded>=0 ? loaded!=t.value : !invariant(t.value)) return false;
    advance();
    if(pc!=end-2) return false;
    transfers.emplace(head,t);
    return true;
}

// A zero-based unit-stride loop with one exit and a non-trapping body can
// run min(limit, fuel) iterations. Charge the completed iterations plus the
// final condition test on exit. Keep the ordinary per-test tick for all
// other loops, especially cancellable kernels and loops with checked exits.
void Plan::countedLoops(const std::vector<Slots> &live,const std::vector<int> &defs) {
    if(f.needs_cancel) return;
    const auto &code=f.code;
    auto next=[&](size_t pc) {
        while(++pc<code.size() && skip[pc]) {}
        return pc;
    };
    for(size_t end=0;end<code.size();++end) {
        if(code[end].op!=Op::Jump || code[end].immediate>=end) continue;
        size_t head=code[end].immediate;
        if(!head || code[head].op!=Op::Tick) continue;
        size_t cmp=next(head),branch=next(cmp);
        if(branch>=end || !fused[cmp] || code[cmp].op!=Op::Lt || code[cmp].type!=Type::I64 ||
           code[branch].op!=Op::JumpFalse || code[branch].immediate!=end+1) continue;
        int index=code[cmp].a,limit=code[cmp].b;
        if(transferLoop(head,branch,end,index,limit,live,defs)) continue;
        size_t initPc=head-1;
        while(initPc && !target(initPc) && (code[initPc].op==Op::Mul || code[initPc].op==Op::Add ||
              code[initPc].op==Op::Sub) && output(code[initPc])!=index) --initPc;
        const auto &init=code[initPc],&step=code[end-2],&update=code[end-1];
        if(init.op!=Op::Copy || init.dst!=index || !constant(init.a) || loc[init.a].bits ||
           skip[initPc] || step.op!=Op::Add || step.a!=index || !constant(step.b) || loc[step.b].bits!=1 ||
           update.op!=Op::Copy || update.a!=step.dst || update.dst!=index || loc[index].reg<0 ||
           (constant(limit) && (int64_t)loc[limit].bits<=0)) continue;
        bool ok=true;
        for(size_t n=0;n<code.size() && ok;++n) {
            const auto &i=code[n];
            if(n>head && n<end-1 && (output(i)==index || (output(i)==limit && !constant(limit)))) ok=false;
            if(n>branch && n<end) {
                if(i.op==Op::Return || i.op==Op::Tick || i.op==Op::Math || !canDiscard(i) ||
                   (!skip[n] && (i.op==Op::Bounds || i.op==Op::Require))) ok=false;
            }
            if(i.op!=Op::Jump && i.op!=Op::JumpFalse) continue;
            if(n==branch || n==end || skip[n]) continue;
            if(n<head || n>end) {
                if(i.immediate>=head && i.immediate<=end) ok=false;
            } else if(i.immediate<=n || i.immediate>end-2) ok=false;
        }
        if(!ok) continue;
        // A short, contiguous fill with an invariant value can use paired
        // stores. If the budget is short the original loop still writes
        // exactly the permitted prefix before reporting the failed tick.
        size_t fill=0,first=next(branch);
        if(constant(limit) && loc[limit].bits<=64 && first<end-2 && next(first)==end-2) {
            const auto &store=code[first];
            if(store.op==Op::Store && store.b==index && store.dst!=index &&
               displacement[first]==0 && (constant(store.dst) || live[head][store.dst]))
                fill=first;
        }
        // Bound code growth and keep the end compare in the immediate
        // range on both architectures. Leave remainders to the scalar loop.
        bool unroll=false;
        if(!fill && constant(limit) && loc[limit].bits>=8 && loc[limit].bits<4095 &&
           loc[limit].bits%4==0) {
            unsigned ops=0;
            for(size_t n=branch+1;n<end;++n) if(!skip[n]) ++ops;
            unroll=ops<=16;
        }
        Loop loop{head,branch+1,end,fill,index,limit,live[end+1][index],unroll,-1,0,-1};
        // A contiguous load, a single-use chain of floating operations
        // and a contiguous store can run in groups. Only invariant operands
        // may be broadcast. The final counter stays live, but intermediate
        // results must die inside the loop. An empty chain is a bitwise copy.
        if(!unroll && first<end-2 && code[first].op==Op::Load &&
           code[first].b==index && !displacement[first] && loc[code[first].a].reg>=0 &&
           singleUse[code[first].dst] && singleUse[step.dst]) {
            Stream stream{code[first].a,-1,{}};
            int value=code[first].dst;
            size_t pc=next(first);
            for(;pc<end-2 && stream.steps.size()<4;pc=next(pc)) {
                const auto &i=code[pc];
                if(i.type!=Type::F64 || i.op<Op::Add || i.op>Op::Div ||
                   (i.a!=value && i.b!=value) || !singleUse[i.dst]) break;
                int scalar=i.a==value?i.b:i.a;
                if(!constant(scalar) && !live[head][scalar]) break;
                stream.steps.push_back({i.op,scalar,i.b==value});
                value=i.dst;
            }
            if(pc<end-2 && next(pc)==end-2 && code[pc].op==Op::Store &&
               code[pc].type==code[first].type && code[pc].dst==value &&
               code[pc].b==index && !displacement[pc] && loc[code[pc].a].reg>=0) {
                stream.dst=code[pc].a;
                loop.stream=(int)streams.size();
                streams.push_back(std::move(stream));
            }
        }
        if(!fill) recordWalk(loop,live[head],live[end+1],defs);
        loops[head]=loops[end]=loop;
        skip[cmp]=skip[branch]=true;
    }
}

// Hoist non-trapping arithmetic whose inputs keep the same value throughout
// a single-entry loop. Reorder existing instructions, then rebuild branch
// targets and liveness. Loads stay in place, even for read-only parameters.
bool Plan::hoist(const std::vector<Slots> &live) {
    const size_t size=f.code.size();
    std::vector<size_t> place(size),order(size),position(size+1);
    std::iota(place.begin(),place.end(),0);
    std::vector<unsigned> writes(f.slots);
    for(size_t s=0;s<f.argument_slots();++s) ++writes[s];
    for(auto &i:f.code) if(output(i)>=0) ++writes[i.dst];
    bool changed=false;
    for(size_t end=0;end<size;++end) {
        const auto &jump=f.code[end];
        if(jump.op!=Op::Jump || jump.immediate>=end) continue;
        const size_t head=jump.immediate;
        if(f.code[head].op!=Op::Tick) continue;
        bool external=false;
        Slots modified;
        for(size_t n=0;n<size;++n) {
            const auto &i=f.code[n];
            if(n>=head && n<=end) {
                if(output(i)>=0) modified.set(i.dst);
            } else if(!skip[n] && (i.op==Op::Jump || i.op==Op::JumpFalse) &&
                      i.immediate>=head && i.immediate<=end) {
                external=true;
                break;
            }
        }
        if(external) continue;
        auto fixed=[&](int s){return constant(s) || (!modified[s] && live[head][s]);};
        for(size_t pc=head+1;pc<end;++pc) {
            auto &i=f.code[pc];
            if(skip[pc] || target(pc) || place[pc]!=pc ||
               (i.op!=Op::Mul && i.op!=Op::Add && i.op!=Op::Sub)) continue;
            if(writes[i.dst]!=1 || !live[pc+1][i.dst] || !fixed(i.a) || !fixed(i.b)) continue;
            place[pc]=head;
            changed=true;
        }
    }
    if(!changed) return false;
    std::iota(order.begin(),order.end(),0);
    std::stable_sort(order.begin(),order.end(),[&](size_t a,size_t b) {
        if(place[a]!=place[b]) return place[a]<place[b];
        return place[a]!=a && place[b]==b;
    });
    for(size_t n=0;n<size;++n) position[order[n]]=n;
    position[size]=size;
    auto code=f.code;
    auto omitted=skip;
    auto divides=fastDivide;
    auto offsets=displacement;
    std::fill(targets.begin(),targets.end(),false);
    for(size_t n=0;n<size;++n) {
        size_t old=order[n];
        skip[n]=omitted[old];
        fastDivide[n]=divides[old];
        displacement[n]=offsets[old];
        auto &i=f.code[n];
        i=code[old];
        if(i.op!=Op::Jump && i.op!=Op::JumpFalse) continue;
        if(skip[n]) i.immediate=n+1;
        else {i.immediate=position[i.immediate];targets[i.immediate]=true;}
    }
    return true;
}

// Turn a disjunction of two adjacent integer values into one unsigned
// range check. The subtraction intentionally wraps across the i64 boundary.
// The right side must be a pure test of the same value with no other uses.
bool Plan::foldAlternatives(const std::vector<Slots> &live) {
    std::vector<size_t> active;
    std::vector<unsigned> incoming(f.code.size()+1);
    for(size_t pc=0;pc<f.code.size();++pc) {
        if(skip[pc]) continue;
        active.push_back(pc);
        auto &i=f.code[pc];
        if(i.op==Op::Jump || i.op==Op::JumpFalse) ++incoming[i.immediate];
    }
    bool changed=false;
    for(size_t j=6;j<active.size();++j) {
        size_t first=active[j-6],last=active[j];
        auto &guard=f.code[last];
        if(guard.op!=Op::Require || incoming[last]!=1) continue;
        auto &left=f.code[first],&a=f.code[active[j-5]],&neg=f.code[active[j-4]];
        auto &branch=f.code[active[j-3]],&right=f.code[active[j-2]],&b=f.code[active[j-1]];
        if(left.op!=Op::Eq || left.type!=Type::I64 || !constant(left.b) ||
           a.op!=Op::Copy || a.a!=left.dst || a.dst!=guard.a ||
           neg.op!=Op::Eq || neg.type!=Type::Bool || neg.a!=left.dst ||
           !constant(neg.b) || loc[neg.b].bits!=0 ||
           branch.op!=Op::JumpFalse || branch.a!=neg.dst || branch.immediate!=last ||
           right.op!=Op::Eq || right.a!=left.a || !constant(right.b) ||
           b.op!=Op::Copy || b.a!=right.dst || b.dst!=guard.a) continue;
        bool safe=true;
        for(size_t pc=first;pc<last;++pc) {
            int d=output(f.code[pc]);
            if((pc!=first && target(pc)) || (d>=0 && (d==left.a || live[last+1][d]))) safe=false;
        }
        if(!safe) continue;
        int lo=left.b,hi=right.b;
        if(loc[hi].bits+1==loc[lo].bits) std::swap(lo,hi);
        if(loc[lo].bits+1!=loc[hi].bits) continue;
        left={Op::Require,Type::I64,-1,left.a,lo,2,guard.line,guard.function};
        for(size_t k=j-5;k<=j;++k) skip[active[k]]=true;
        targets[last]=false;
        changed=true;
    }
    return changed;
}

void Plan::allocate(unsigned gp,unsigned fp,unsigned volatileGP,unsigned volatileFP,Writebacks *writebacks) {
    const size_t size=f.code.size();
    std::vector<Slots> live(size+1);
    // Solve liveness including loop backedges. Never remove guards, observable
    // stores, ticks, or the zeroing of addressable locals.
    auto after=[&](size_t pc) {
        const auto &i=f.code[pc];
        if(i.op==Op::Return) return Slots{};
        if(i.op==Op::Jump) return live[i.immediate];
        if(i.op==Op::JumpFalse) return live[pc+1]|live[i.immediate];
        return live[pc+1];
    };
    auto dead=[&](const Instruction &i,const Slots &out) {
        int dst=output(i);
        return dst>=0 && !storage[dst] && !out[dst] && canDiscard(i);
    };
    auto solve=[&] {
        bool changed;
        do {
            changed=false;
            for(size_t pc=size;pc--;) {
                auto &i=f.code[pc];
                Slots in=after(pc);
                if(!skip[pc] && !dead(i,in)) {
                    if(output(i)>=0) in.reset(i.dst);
                    operands(f,i,[&](int s){ if(!constant(s)) in.set(s); });
                }
                if(in!=live[pc]) { live[pc]=in; changed=true; }
            }
        } while(changed);
    };
    solve();
    if(hoist(live)) {
        std::fill(live.begin(),live.end(),Slots{});
        solve();
    }
    for(size_t pc=0;pc<size;++pc) if(dead(f.code[pc],after(pc))) skip[pc]=true;
    if(foldAlternatives(live)) {
        std::fill(live.begin(),live.end(),Slots{});
        solve();
    }
    arguments=live[0];

    std::vector<Slots> conflict(f.slots);
    std::vector<int> score(f.slots),uses(f.slots),defs(f.slots),depth(size+1);
    std::vector<std::vector<int>> preferred(f.slots);
    Slots acrossCall;
    for(size_t pc=0;pc<size;++pc) {
        auto &i=f.code[pc];
        if(i.op==Op::Jump && i.immediate<pc) { ++depth[i.immediate]; --depth[pc+1]; }
    }
    for(size_t s=0;s<f.argument_slots();++s) {
        if(arguments[s]) conflict[s]=arguments;
        ++defs[s];
    }
    int loopDepth=0;
    for(size_t pc=0;pc<size;++pc) {
        loopDepth+=depth[pc];
        auto &i=f.code[pc];
        if(skip[pc]) continue;
        Slots out=after(pc);
        if(dead(i,out)) {skip[pc]=true;continue;}
        const int weight=1<<(3*std::min(loopDepth,4));
        operands(f,i,[&](int s){++uses[s];score[s]+=weight;});
        if(needsCall(i)) {
            if(i.dst>=0) out.reset(i.dst);
            acrossCall|=out;
        }
        if(output(i)<0) continue;
        ++defs[i.dst];
        out.reset(i.dst);
        // A copy and its source agree until one is overwritten. A later
        // write that can separate them will introduce its own interference.
        if(i.op==Op::Copy) out.reset(i.a);
        conflict[i.dst]|=out;
        score[i.dst]+=weight;
        if(i.a>=0 && floating(i.a)==floating(i.dst) &&
           (i.op==Op::Copy || i.op==Op::Add || i.op==Op::Sub || i.op==Op::Mul || i.op==Op::Div)) {
            preferred[i.dst].push_back(i.a);
            preferred[i.a].push_back(i.dst);
        }
    }
    for(size_t pc=0;pc<size;++pc) {
        auto &i=f.code[pc];
        if(skip[pc] || !comparison(i.op)) continue;
        size_t next=pc+1;
        while(next<size && skip[next] && !target(next)) ++next;
        if(next<size && !target(next) && f.code[next].a==i.dst &&
           (f.code[next].op==Op::JumpFalse || f.code[next].op==Op::Require) &&
           !after(next)[i.dst]) {
            // Flags replace a dead comparison result even when other loop
            // copies reuse the same temporary for their own predicates.
            fused[pc]=fused[next]=true;
            if(defs[i.dst]==1 && uses[i.dst]==1) score[i.dst]=0;
        }
    }
    // Merge paired constant bounds only if both failures report the
    // same source location. Subtract the lower end modulo 2^64 so an
    // unsigned comparison rejects values outside either end of the range.
    auto next=[&](size_t pc) {
        while(++pc<size && skip[pc] && !target(pc)) {}
        return pc;
    };
    for(size_t pc=0;pc<size;++pc) {
        auto &lo=f.code[pc];
        if(skip[pc] || !fused[pc] || lo.op!=Op::Ge || lo.type!=Type::I64 || !constant(lo.b)) continue;
        size_t g=next(pc),hi=next(g);
        if(hi>=size || target(hi) || skip[hi] || !fused[hi] || f.code[g].op!=Op::Require) continue;
        auto &limit=f.code[hi];
        if((limit.op!=Op::Lt && limit.op!=Op::Le) || limit.a!=lo.a || !constant(limit.b)) continue;
        uint64_t lower=loc[lo.b].bits,upper=loc[limit.b].bits;
        if((int64_t)upper<(int64_t)lower) continue;
        uint64_t width=upper-lower+(limit.op==Op::Le);
        if(!width || width>INT32_MAX) continue;
        size_t h=next(hi);
        auto &guard=f.code[h];
        if(guard.op!=Op::Require || guard.line!=f.code[g].line || guard.function!=f.code[g].function) continue;
        skip[pc]=skip[g]=skip[hi]=true;
        guard.a=lo.a;
        guard.b=lo.b;
        guard.immediate=width;
        guard.type=Type::I64;
    }
    for(int s=0;s<f.slots;++s) if(uses[s]==1 && defs[s]==1) singleUse.set(s);
    selectValues();
    for(int s=0;s<f.slots;++s) if(conflict[s].any())
        for(int t=0;t<f.slots;++t) if(conflict[s][t]) conflict[t].set(s);
    for(const auto &r:f.local_storage)
        for(size_t n=0;n<r.cells;++n) loc[r.first+n].stack=frameSlots++;
    std::vector<int> order;
    for(int s=0;s<f.slots;++s)
        if(!storage[s] && !constant(s) && score[s]) order.push_back(s);
    // Give loop-carried values first choice over the short-lived values
    // which feed them, then coalesce arithmetic and copies into that home.
    for(int s:order) if(defs[s]>1) score[s]+=score[s]/2;
    std::stable_sort(order.begin(),order.end(),[&](int a,int b){return score[a]>score[b];});
    // One home per slot across the entire CFG. No spill code is needed at
    // branches and joins. Pressure beyond the register budget stays on stack.
    std::vector<Slots> ints(gp),floats(fp),spills;
    for(int s:order) {
        auto &bank=floating(s)?floats:ints;
        unsigned first=acrossCall[s] ? (floating(s)?volatileFP:volatileGP) : 0;
        auto assign=[&](unsigned r) {
            if(r<first || r>=bank.size() || (bank[r]&conflict[s]).any()) return false;
            loc[s].reg=(int)r;
            bank[r].set(s);
            auto &count=floating(s)?fpCount:gpCount;
            count=std::max(count,r+1);
            return true;
        };
        for(int t:preferred[s]) if(loc[t].reg>=0 && assign(loc[t].reg)) break;
        if(loc[s].reg<0) for(unsigned r=first;r<bank.size();++r) if(assign(r)) break;
        if(loc[s].reg<0) {
            size_t cell=0;
            while(cell<spills.size() && (spills[cell]&conflict[s]).any()) ++cell;
            if(cell==spills.size()) spills.emplace_back();
            spills[cell].set(s);
            loc[s].stack=frameSlots+(int)cell;
        }
    }
    frameSlots+=(int)spills.size();
    outgoing=frameSlots;
    for(auto &c:f.calls) frameSlots=std::max(frameSlots,outgoing+int(sizeof(Call)/8+c.arguments.size()));
    // Keep each frame under a page, including ABI save areas and shadow space.
    if(frameSlots>448) throw std::runtime_error("native backend frame limit exceeded (448 stack cells)");
    countedLoops(live,defs);
    if(writebacks) {
        for(size_t pc=0;pc<size;++pc) if(loops[pc].body && pc==loops[pc].head)
            cacheFields(loops[pc],volatileFP,live,defs,*writebacks);
    }
}

// A large straight-line expression can exhaust the virtual slot budget
// just naming copies of its inputs. Build a value graph for pure arithmetic
// and schedule producers immediately before their first use. This keeps
// independent terms out of the spill frame without reassociating any sums.
static bool compactExpression(Function &f) {
    if(!f.calls.empty() || !f.local_storage.empty() || f.code.empty() ||
       f.code.back().op!=Op::Return || f.code.back().a<0) return false;
    const int args=(int)f.argument_slots();
    std::vector<int> value(f.slots,-1);
    std::iota(value.begin(),value.begin()+args,0);
    std::vector<Instruction> nodes;
    for(size_t pc=0;pc+1<f.code.size();++pc) {
        auto i=f.code[pc];
        if(i.op==Op::Copy) {value[i.dst]=value[i.a];continue;}
        if(i.op!=Op::Constant && i.op!=Op::Add && i.op!=Op::Sub &&
           i.op!=Op::Mul && i.op!=Op::Neg) return false;
        if(i.a>=0) i.a=value[i.a];
        if(i.b>=0) i.b=value[i.b];
        value[i.dst]=args+(int)nodes.size();
        nodes.push_back(i);
    }
    auto ret=f.code.back();
    const int root=value[ret.a];
    std::vector<int> slot(args+nodes.size(),-1),pending{root};
    std::iota(slot.begin(),slot.begin()+args,0);
    f.slot_types.resize(args);
    f.code.clear();
    // Use an explicit stack even for deeply nested expressions.
    while(!pending.empty()) {
        int id=pending.back();
        if(slot[id]<0) {
            auto i=nodes[id-args];
            if(i.a>=0 && slot[i.a]<0) {pending.push_back(i.a);continue;}
            if(i.b>=0 && slot[i.b]<0) {pending.push_back(i.b);continue;}
            if(i.a>=0) i.a=slot[i.a];
            if(i.b>=0) i.b=slot[i.b];
            slot[id]=i.dst=(int)f.slot_types.size();
            f.slot_types.push_back(i.type);
            f.code.push_back(i);
        }
        pending.pop_back();
    }
    ret.a=slot[root];
    f.code.push_back(ret);
    f.slots=(int)f.slot_types.size();
    return f.slots<=MaxSlots;
}

static Function prepareFunction(const Module &m,size_t index,const std::vector<bool> &sites) {
    const auto &fn=m.functions[index];
    if(fn.slots>MaxSlots) {
        Function reduced=fn;
        if(compactExpression(reduced)) return reduced;
    }
    return flatten(m,index,MaxSlots,&sites);
}
}

void lower(Module &m) {
    std::vector<std::shared_ptr<Executable>> entries;
    std::vector<native::Plan::Callee> helpers;
    // Declarations are topological. Budget fully expanded small subtrees
    // per call site. Larger callees already have a callable native entry.
    struct Cost {size_t slots,code,storage;};
    std::vector<Cost> expanded;
    const bool noinline=std::getenv("SQGI_KERNEL_NOINLINE")!=nullptr;
    for(size_t n=0;n<m.functions.size();++n) {
        const auto &fn=m.functions[n];
        Cost own={(size_t)fn.slots,fn.code.size(),0};
        for(auto &r:fn.local_storage) {own.slots+=r.cells;own.code+=r.cells;own.storage+=r.cells;}
        Cost tree=own;
        auto add=[](Cost &a,Cost b,size_t args) {
            a.slots=std::min<size_t>(a.slots+b.slots,8193);
            a.code=std::min<size_t>(a.code+b.code+args,8193);
            a.storage=std::min<size_t>(a.storage+b.storage,8193);
        };
        // A non-void return expands to a copy followed by a jump.
        for(auto &i:fn.code) if(i.op==Op::Return && i.type!=Type::Void) ++tree.code;
        for(auto &c:fn.calls) add(tree,expanded[c.function],c.arguments.size());
        expanded.push_back(tree);
        std::vector<bool> sites;
        const size_t budget=std::min<size_t>(native::MaxSlots,own.slots+768);
        for(auto &c:fn.calls) {
            auto cost=expanded[c.function],total=own;
            add(total,cost,c.arguments.size());
            bool in=!noinline && (tree.slots<=384 || cost.slots<=128) &&
                    total.slots<=budget && total.code<=8192 && total.storage<=320;
            sites.push_back(in);
            if(in) own=total;
        }
        native::Plan plan(native::prepareFunction(m,n,sites));
        // The callee is already compiled. Forward only the fields it reads,
        // including fuel and cancellation needed by deeper descendants.
        bool cancel=plan.ticks && plan.f.needs_cancel;
        for(auto &c:plan.f.calls) {
            const auto &helper=helpers.at(c.function);
            plan.callees.push_back(helper);
            plan.ticks|=helper.ticks;
            cancel|=helper.cancel;
        }
        auto bytes=native::emit(plan);
        m.stats.object_bytes+=bytes.size();
        entries.push_back(std::make_shared<Executable>(bytes,uses_floating_environment(plan.f)));
        native::Plan::Callee info{(uintptr_t)entries.back()->prepared().entry,plan.ticks,cancel,{}};
        for(size_t s=0;s<plan.f.argument_slots();++s) info.arguments.set(s,plan.arguments[s]);
        helpers.push_back(info);
    }
    m.native=std::move(entries);
}
PreparedCall prepare(const Module &m,size_t index) {return m.native.at(index)->prepared();}
Status execute(const Module &m,size_t index,Call &call) {return execute(prepare(m,index),call);}
Status execute(PreparedCall prepared,Call &call) {return runPrepared(prepared,call);}
}
