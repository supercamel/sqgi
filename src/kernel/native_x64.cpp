// x86-64 lowering for the register-allocated typed kernel IR.
#include "native.h"
#include "math.h"
#include <algorithm>
#include <map>
#include <cstddef>
#include <climits>
#include <cstring>

namespace sqkernel { namespace native {
unsigned roundingInstruction(size_t builtin) {
    // ROUNDSD uses an explicit direction with bit 3 suppressing precision
    // exceptions. Its nearest mode rounds ties to even, unlike round().
#if defined(__GNUC__) && defined(__x86_64__)
    if(!__builtin_cpu_supports("sse4.1")) return 0;
    auto fn=math_builtin(builtin).unary;
    if(fn==math_floor) return 9;
    if(fn==math_ceil) return 10;
    if(fn==math_trunc) return 11;
#endif
    return 0;
}
namespace {
enum { AX, CX, DX, BX, SP, BP, SI, DI, Fuel=12 };
#ifdef _WIN32
constexpr int gp[]={8,9,10,11,DI,SI,BX,13,14,15};
constexpr unsigned volatileGP=4, fpRegisters=4; // XMM6..15 are nonvolatile
constexpr int arg=CX, shadow=32;
#else
constexpr int gp[]={8,9,10,11,DI,SI,BX,13,14,15};
constexpr unsigned volatileGP=6, fpRegisters=14;
constexpr int arg=DI, shadow=0;
#endif
constexpr int Below=2, Equal=4, NotEqual=5, Above=7, Less=12;
struct Emitter {
    Plan &p;
    std::vector<unsigned char> bytes;
    struct Fix { size_t offset,target; };
    struct Failure {size_t offset; Status status; int line,function;};
    std::vector<Fix> branches;
    std::vector<Failure> failures;
    std::vector<const Instruction*> memoryOperand;
    std::vector<int> saved;
    std::vector<size_t> slow[2];
    std::vector<std::pair<size_t,uint64_t>> literals;
    int frame=0,base=0,condition=-1,call=BP,fuel=Fuel;
    explicit Emitter(Plan &p):p(p) {}
    void b(unsigned v) {bytes.push_back((unsigned char)v);}
    void word(uint32_t v) {for(int j=0;j<4;++j)b(v>>(8*j));}
    void rex(bool wide,int reg,int rm,int index=-1) {
        unsigned bits=(wide?8:0)|(reg>=8?4:0)|(index>=8?2:0)|(rm>=8?1:0);
        if(bits)b(0x40|bits);
    }
    void opcode(unsigned op) {if(op>255)b(op>>8);b(op);}
    // ModRM.reg is the first operand here, regardless of opcode direction.
    void rr(unsigned op,int r,int m,bool wide=true) {
        rex(wide,r,m);opcode(op);b(0xc0|((r&7)<<3)|(m&7));
    }
    void mem(unsigned op,int r,int m,int offset=0,int index=-1,int scale=3,bool wide=true) {
        rex(wide,r,m,index);opcode(op);
        addressBytes(r,m,offset,index,scale);
    }
    void addressBytes(int r,int m,int offset,int index,int scale) {
        int mode=(!offset && (m&7)!=5)?0:(offset>=-128 && offset<=127)?1:2;
        bool sib=index>=0 || (m&7)==4;
        b((mode<<6)|((r&7)<<3)|(sib?4:m&7));
        if(sib)b((index<0?0x20:(scale<<6)|((index&7)<<3))|(m&7));
        if(mode==1)b(offset);
        if(mode==2)word((uint32_t)offset);
    }
    void imm(int r,uint64_t bits) {
        if(!bits) {rr(0x31,r,r,false);return;}
        bool wide=bits>UINT32_MAX;
        if(wide && bits==(uint64_t)(int64_t)(int32_t)bits) {
            rr(0xc7,0,r);word((uint32_t)bits);return;
        }
        rex(wide,0,r);b(0xb8|(r&7));word((uint32_t)bits);if(wide)word(bits>>32);
    }
    void mov(int d,int s) {if(d!=s)rr(0x8b,d,s);}
    void fmov(int d,int s) {if(d!=s)rr(0x0f28,d,s,false);}
    void tofp(int d,int s) {b(0x66);rr(0x0f6e,d,s);}
    void fromfp(int d,int s) {b(0x66);rr(0x0f7e,s,d);}
    void fpMem(bool store,int r,int m,int off,int idx=-1) {
        b(0xf2);mem(store?0x0f11:0x0f10,r,m,off,idx,3,false);
    }
    int stack(int s) const {return base+8*p.loc[s].stack;}
    int home(int s,int tmp=AX) const {
        int r=p.loc[s].reg;
        return r<0?tmp:p.floating(s)?2+r:gp[r];
    }
    int read(int s,int tmp=AX) {
        const auto &l=p.loc[s];
        if(l.reg>=0)return home(s);
        if(l.constant)imm(tmp,l.bits);
        else mem(0x8b,tmp,SP,stack(s));
        return tmp;
    }
    void literal(unsigned op,int d,uint64_t bits) {
        b(0xf2);rex(false,d,0);opcode(op);b(((d&7)<<3)|5);
        literals.emplace_back(bytes.size(),bits);word(0);
    }
    void emitLiterals() {
        if(literals.empty())return;
        while(bytes.size()%8)b(0);
        std::map<uint64_t,size_t> pool;
        for(auto &lit:literals) {
            auto entry=pool.emplace(lit.second,bytes.size());
            if(entry.second){word(lit.second);word(lit.second>>32);}
            patch(lit.first,entry.first->second);
        }
    }
    int fp(int s,int tmp=0) {
        const auto &l=p.loc[s];
        if(l.reg>=0)return home(s);
        if(l.constant) {
            if(!l.bits) rr(0x0f57,tmp,tmp,false);
            else literal(0x0f10,tmp,l.bits);
        } else fpMem(false,tmp,SP,stack(s));
        return tmp;
    }
    void write(int s,int r) {
        if(p.loc[s].reg>=0)mov(home(s),r);
        else mem(0x89,r,SP,stack(s));
    }
    void putfp(int s,int r) {
        if(p.loc[s].reg>=0)fmov(home(s),r);
        else fpMem(true,r,SP,stack(s));
    }
    bool small(int s) const {
        return p.constant(s) && p.loc[s].bits==(uint64_t)(int64_t)(int32_t)p.loc[s].bits;
    }
    void immediate(int op,int reg,int value) {
        bool byte=value>=-128 && value<=127;
        rr(byte?0x83:0x81,op,reg);
        if(byte)b(value);else word((uint32_t)value);
    }
    size_t jump(int cc=-1) {
        if(cc<0)b(0xe9);else {b(0x0f);b(0x80|cc);}
        size_t pos=bytes.size();word(0);return pos;
    }
    void patch(size_t pos,size_t target) {
        int64_t delta=(int64_t)target-(int64_t)(pos+4);
        if(delta<INT32_MIN || delta>INT32_MAX) throw std::runtime_error("kernel jump out of range");
        uint32_t d=(uint32_t)delta;
        memcpy(bytes.data()+pos,&d,4);
    }
    void fail(int cc,Status status,const Instruction &i) {
        failures.push_back({jump(cc),status,i.line,i.function});
    }
    // Fold a single-use load into the right operand of a scalar SSE
    // instruction. Require adjacency after allocation so the base and
    // index are still in their original homes. Keep operand order intact.
    void foldLoads() {
        const auto &code=p.f.code;
        memoryOperand.resize(code.size());
        for(size_t pc=0;pc<code.size();++pc) {
            const auto &load=code[pc];
            if(load.op!=Op::Load || load.type!=Type::F64 || p.skip[pc] || p.scanOffset[pc]>=0 ||
               !p.singleUse[load.dst]) continue;
            size_t next=pc+1;
            while(next<code.size() && p.skip[next] && !p.target(next)) ++next;
            if(next==code.size() || p.target(next)) continue;
            const auto &i=code[next];
            if(i.type==Type::F64 && i.op>=Op::Add && i.op<=Op::Div && i.b==load.dst) {
                memoryOperand[next]=&load;
                p.skip[pc]=true;
            }
        }
    }
    void prologue() {
        for(auto &i:p.f.code) if(i.op==Op::Math) {
            auto fn=math_builtin(i.immediate).binary;
            if(fn==math_fmin || fn==math_fmax)p.calls=true;
        }
#ifndef _WIN32
        if(!p.calls && p.gpCount<=4)call=DI;
        if(!p.calls && p.gpCount<=5)fuel=SI;
#endif
        if(call==BP)saved.push_back(BP);
        if(p.ticks && fuel==Fuel)saved.push_back(Fuel);
        for(unsigned r=volatileGP;r<p.gpCount;++r)saved.push_back(gp[r]);
        for(int r:saved) {rex(false,0,r);b(0x50|(r&7));}
        base=p.calls?shadow:0;
        frame=base+p.frameSlots*8;
        if(p.calls && ((saved.size()*8+frame)&15)!=8)frame+=8;
        if(frame)immediate(5,SP,frame);
        mov(call,arg);
        if(p.ticks)mem(0x8b,fuel,call,offsetof(Call,fuel));
        if(p.arguments.any())mem(0x8b,DX,call,offsetof(Call,arguments));
        for(size_t s=0;s<p.f.argument_slots();++s)if(p.arguments[s]) {
            int d=home((int)s);
            if(p.floating((int)s)) {fpMem(false,d,DX,(int)s*8);putfp((int)s,d);}
            else {mem(0x8b,d,DX,(int)s*8);write((int)s,d);}
        }
    }
    void epilogue() {
        if(p.ticks)mem(0x89,fuel,call,offsetof(Call,fuel));
        if(frame)immediate(0,SP,frame);
        for(auto it=saved.rbegin();it!=saved.rend();++it) {rex(false,0,*it);b(0x58|(*it&7));}
        b(0xc3);
    }
    void arithmetic(const Instruction &i) {
        int d=home(i.dst);
        if(i.type==Type::F64) {
            int a=fp(i.a);
            unsigned op=i.op==Op::Add?0x0f58:i.op==Op::Sub?0x0f5c:i.op==Op::Mul?0x0f59:0x0f5e;
            if(auto load=memoryOperand[&i-p.f.code.data()]) {
                auto addr=address(*load);
                fmov(d,a);b(0xf2);mem(op,d,addr.ptr,addr.off,addr.index,3,false);
            } else if(p.loc[i.b].reg<0) {
                fmov(d,a);
                if(p.constant(i.b))literal(op,d,p.loc[i.b].bits);
                else {b(0xf2);mem(op,d,SP,stack(i.b),-1,3,false);}
            } else {
                int c=home(i.b);
                if(d==c && d!=a)d=0;
                fmov(d,a);b(0xf2);rr(op,d,c,false);
            }
            putfp(i.dst,d);
        } else if(p.fastDivide[&i-p.f.code.data()]) {
            int a=read(i.a,CX);
            unsigned divisor=(unsigned)p.loc[i.b].bits;
            Reciprocal inv(divisor);
            if(!inv.multiplier) {
                mov(d,a);
                if(i.op==Op::Rem)immediate(4,d,divisor-1);
                else if(inv.shift) {rr(0xc1,5,d);b(inv.shift);}
            } else {
                imm(AX,inv.multiplier);
                rr(0xf7,4,a); // mul: high half in rdx
                rr(0xc1,5,DX);b(inv.shift);
                if(i.op==Op::Rem) {
                    rr(0x69,DX,DX);word(divisor);
                    mov(d,a);rr(0x2b,d,DX);
                } else mov(d,DX);
            }
            write(i.dst,d);
        } else if(i.op==Op::Div || i.op==Op::Rem) {
            // IDIV also leaves the remainder in DX. Plain slot copies use
            // AX or the allocated homes, so a named quotient can still share
            // the division. Stop at joins or writes to either operand.
            if(i.op==Op::Rem && !p.constant(i.b)) {
                size_t pc=&i-p.f.code.data();
                while(pc && !p.target(pc)) {
                    const auto &prev=p.f.code[--pc];
                    if(p.skip[pc]) continue;
                    if(prev.dst==i.a || prev.dst==i.b) break;
                    if(prev.op==Op::Copy) continue;
                    if(prev.op==Op::Div && prev.type==Type::I64 && prev.a==i.a && prev.b==i.b) {
                        write(i.dst,DX);
                        return;
                    }
                    break;
                }
            }
            int shift=p.divisionShift(i.b);
            if(shift>=0) {
                int a=read(i.a);
                if(!shift) {
                    if(i.op==Op::Rem) imm(d,0);
                    else mov(d,a);
                } else {
                    // Bias negatives by 2^shift-1 for truncation toward zero.
                    mov(CX,a);
                    if(shift>1) {rr(0xc1,7,CX);b(63);}
                    rr(0xc1,5,CX);b(64-shift);
                    rr(0x03,CX,a);
                    rr(0xc1,7,CX);b(shift);
                    if(i.op==Op::Rem) {
                        rr(0xc1,4,CX);b(shift);
                        mov(d,a);rr(0x2b,d,CX);
                    } else mov(d,CX);
                }
                write(i.dst,d);
                return;
            }
            mov(AX,read(i.a));mov(CX,read(i.b,CX));
            rr(0x85,CX,CX);fail(Equal,ArithmeticError,i);
            immediate(7,CX,-1);
            size_t normal=jump(NotEqual);
            if(i.op==Op::Div) {
                imm(DX,uint64_t(1)<<63);rr(0x39,DX,AX);fail(Equal,ArithmeticError,i);
            } else imm(CX,1); // INT64_MIN % -1 is zero, but idiv traps.
            patch(normal,bytes.size());b(0x48);b(0x99);rr(0xf7,7,CX);
            write(i.dst,i.op==Op::Rem?DX:AX);
        } else {
            int lhs=i.a,rhs=i.b;
            if(i.op==Op::Mul && small(lhs)) std::swap(lhs,rhs);
            int a=read(lhs);
            if(small(rhs)) {
                int32_t k=(int32_t)p.loc[rhs].bits;
                if(i.op==Op::Mul) {
                    // A single LEA computes a + a * scale for either operand order.
                    if(k==2 || k==3 || k==5 || k==9)mem(0x8d,d,a,0,a,k==2?0:k==3?1:k==5?2:3);
                    else {rr(0x69,d,a);word((uint32_t)k);}
                } else if(d!=a && k!=INT32_MIN)mem(0x8d,d,a,i.op==Op::Add?k:-k);
                else {mov(d,a);immediate(i.op==Op::Add?0:5,d,k);}
            } else {
                int c=read(rhs,CX);
                if(i.op==Op::Add && d!=a)mem(0x8d,d,a,0,c,0);
                else {
                    if(d==c && d!=a)d=AX;
                    mov(d,a);rr(i.op==Op::Add?0x03:i.op==Op::Sub?0x2b:0x0faf,d,c);
                }
            }
            write(i.dst,d);
        }
    }
    void compare(const Instruction &i,bool fused) {
        if(i.type==Type::F64) {
            int a=fp(i.a),c=fp(i.b,1);
            // Reverse < and <= so unordered operands also fail the comparison.
            if(i.op==Op::Lt || i.op==Op::Le)std::swap(a,c);
            b(0x66);rr(0x0f2e,a,c,false);
            if(i.op==Op::Eq || i.op==Op::Ne) {
                bool eq=i.op==Op::Eq;
                rr(eq?0x0f94:0x0f95,0,AX,false);
                rr(eq?0x0f9b:0x0f9a,0,CX,false);
                rr(eq?0x20:0x08,CX,AX,false);
                condition=NotEqual;
                if(!fused) {rr(0x0fb6,AX,AX,false);write(i.dst,AX);}
                return;
            }
            condition=(i.op==Op::Lt || i.op==Op::Gt)?Above:(Below^1);
        } else {
            int a=read(i.a);
            if(small(i.b))immediate(7,a,(int32_t)p.loc[i.b].bits);
            else rr(0x3b,a,read(i.b,CX));
            condition=i.op==Op::Eq?Equal:i.op==Op::Ne?NotEqual:i.op==Op::Lt?Less:
                      i.op==Op::Le?14:i.op==Op::Gt?15:13;
        }
        if(!fused) {
            rr(0x0f90|condition,0,AX,false);
            int d=home(i.dst);rr(0x0fb6,d,AX,false);write(i.dst,d);
        }
    }
    struct Address {int ptr,index,off;};
    Address address(const Instruction &i) {
        int ptr=read(i.a),index=-1,off=p.displacement[&i-p.f.code.data()];
        bool byte=i.op==Op::LoadByte;
        if(small(i.b) && p.loc[i.b].bits<=INT32_MAX/8)off=(int)p.loc[i.b].bits*(byte?1:8);
        else index=read(i.b,CX);
        return {ptr,index,off};
    }
    void storeCell(const Instruction &i,int ptr,int off,int index=-1) {
        // MOV r/m64, imm32 sign-extends the literal. It can also store
        // positive floating zero without materializing a temporary XMM.
        if(small(i.dst)) {mem(0xc7,0,ptr,off,index);word((uint32_t)p.loc[i.dst].bits);}
        else if(i.type==Type::F64) fpMem(true,fp(i.dst),ptr,off,index);
        // Keep DX intact during a record walk. The loop index has a
        // register home, leaving CX available for the stored value.
        else mem(0x89,read(i.dst,index==CX?DX:CX),ptr,off,index);
    }
    void memory(const Instruction &i) {
        auto addr=address(i);
        int ptr=addr.ptr,index=addr.index,off=addr.off;
        bool byte=i.op==Op::LoadByte;
        if(i.op==Op::Store) {
            storeCell(i,ptr,off,index);
        } else {
            int d=home(i.dst);
            if(i.type==Type::F64) {fpMem(false,d,ptr,off,index);putfp(i.dst,d);}
            else {mem(byte?0x0fb6:i.op==Op::ElementAddress?0x8d:0x8b,d,ptr,off,index,byte?0:3,!byte);write(i.dst,d);}
        }
    }
    size_t empty=0;
    void startScan(int ptr) {mov(DX,read(ptr,DX));}
    void alignScan() {
        // Keep the branch-heavy unrolled body on a fetch boundary.
        size_t padding=(-bytes.size())&15;
        while(padding>=7) {b(0x0f);b(0x1f);b(0x80);word(0);padding-=7;}
        for(size_t i=0;i<padding;++i)b(0x90);
    }
    void bumpScan(int stride) {immediate(0,DX,stride);}
    void scanStore(const Instruction &i,int off) {
        storeCell(i,DX,off);
    }
    void advanceScan(int index,int stride) {
        bumpScan(stride);
        immediate(0,home(index),4);
    }
    void copyIndex(int dst,int index,int add) {
        int d=home(dst);
        if(add)mem(0x8d,d,home(index),add);
        else mov(d,home(index));
        write(dst,d);
    }
    void scanLoad(int dst,int off) {
        int d=home(dst);
        if(p.floating(dst)) {fpMem(false,d,DX,off);putfp(dst,d);}
        else {mem(0x8b,d,DX,off);write(dst,d);}
    }
    size_t offset() const {return bytes.size();}
    size_t reserveFuel(int charge) {immediate(5,fuel,charge);return jump(Below);}
    void restoreFuel(int charge) {immediate(0,fuel,charge);}
    void repeat(const Plan::Loop &loop,size_t start) {
        immediate(7,home(loop.index),(int)p.loc[loop.limit].bits);
        patch(jump(Below),start);
    }
    void fill(const Plan::Loop &loop) {
        const auto &store=p.f.code[loop.fill];
        int n=(int)p.loc[loop.limit].bits;
        int ptr=read(store.a,CX);
        if(p.constant(store.dst) && !p.loc[store.dst].bits) rr(0x0f57,0,0,false);
        else {
            if(store.type==Type::F64)fmov(0,fp(store.dst));
            else tofp(0,read(store.dst));
            b(0x66);rr(0x0f14,0,0,false); // unpcklpd
        }
        // MOVUPS permits any cell alignment, including an odd stack slot.
        for(int j=0;j+1<n;j+=2)mem(0x0f11,0,ptr,8*j,-1,3,false);
        if(n&1)fpMem(true,0,ptr,8*(n-1));
        if(loop.liveIndex)imm(home(loop.index),n);
    }
    void beginLoop(const Plan::Loop &loop) {
        mem(0x89,fuel,call,offsetof(Call,fuel));
        int limit=read(loop.limit);
        if(!p.constant(loop.limit)) {
            rr(0x85,limit,limit);
            empty=jump(14); // signed limit <= 0
        }
        rr(0x3b,fuel,limit);
        rr(0x0f47,fuel,limit); // cmova
        rr(0x85,fuel,fuel);
        fail(Equal,BudgetError,p.f.code[loop.head]);
    }
    // VEX.256.66 with W=0 and inverted register extension bits.
    void vex(int map,int op,int d,int a,int breg,int index=-1) {
        b(0xc4);b((d<8?128:0)|(index<8?64:0)|(breg<8?32:0)|map);
        b(((~a&15)<<3)|5);b(op);
        if(index<0)b(0xc0|((d&7)<<3)|(breg&7));
    }
    void transfer(const Plan::Transfer &t) {
        std::vector<size_t> slow;
        const bool copy=t.src.base>=0;
        const int index=home(t.index);
        // AX holds the unsigned trip count. A signed JLE on the subtract
        // also handles signed overflow when the endpoints straddle zero.
        mov(AX,read(t.limit));
        rr(0x2b,AX,index);
        slow.push_back(jump(14));
        rr(0x3b,fuel,AX);
        slow.push_back(jump(6)); // need one more tick for the final test
        auto address=[&](const Plan::Span &s,int ptr) {
            // end is computed modulo 2^64, just like the kernel. Requiring
            // count <= end <= length proves that end-count cannot wrap.
            mov(ptr,read(t.limit,ptr));
            if(s.offset>=0) rr(0x03,ptr,home(s.offset));
            if(s.offset>=0 || s.length!=t.limit) {
                rr(0x3b,ptr,home(s.length));
                slow.push_back(jump(Above));
            }
            rr(0x2b,ptr,AX);
            slow.push_back(jump(Below));
            mem(0x8d,ptr,home(s.base),0,ptr);
        };
        address(t.dst,CX);
        if(copy) {
            address(t.src,DX);
            rr(0x2b,CX,DX);
            immediate(7,CX,64);
            slow.push_back(jump(Below));
            rr(0x03,CX,DX);
        } else {
            if(p.floating(t.value)) fmov(0,fp(t.value));
            else tofp(0,read(t.value,DX));
            b(0x66);rr(0x0f14,0,0,false); // unpcklpd
        }
        rr(0x2b,fuel,AX);
        immediate(5,fuel,1);
        if(t.liveIndex) mov(index,read(t.limit,index));
        // The low three bits of the count survive subtracting eight,
        // including the final borrow. Use them for the exact 4/2/1 tail.
        auto pair=[&](int off) {
            if(copy) {
                mem(0x0f10,0,DX,off,-1,3,false);
                mem(0x0f10,1,DX,off+16,-1,3,false);
            }
            mem(0x0f11,0,CX,off,-1,3,false);
            mem(0x0f11,copy?1:0,CX,off+16,-1,3,false);
        };
        auto advance=[&](int bytes) {
            immediate(0,CX,bytes);
            if(copy) immediate(0,DX,bytes);
        };
        immediate(5,AX,8);
        size_t tail=jump(Below),start=offset();
        pair(0);pair(32);advance(64);
        immediate(5,AX,8);
        patch(jump(Below^1),start);
        patch(tail,offset());
        for(int cells:{4,2,1}) {
            b(0xa8);b(cells); // test al, imm8
            auto skip=jump(Equal);
            if(cells==4) pair(0);
            else if(cells==2) {
                if(copy) mem(0x0f10,0,DX,0,-1,3,false);
                mem(0x0f11,0,CX,0,-1,3,false);
            } else {
                if(copy) fpMem(false,0,DX,0);
                fpMem(true,0,CX,0);
            }
            if(cells>1) advance(cells*8);
            patch(skip,offset());
        }
        branches.push_back({jump(),t.exit});
        for(auto pos:slow) patch(pos,offset());
    }
    void vectorPrefix(const Plan::Loop &loop,const Plan::Stream &stream) {
        bool arithmetic=!stream.steps.empty();
#if defined(__GNUC__) && defined(__x86_64__)
        if(arithmetic && (!__builtin_cpu_supports("avx2") ||
           p.fpCount+stream.steps.size()>fpRegisters)) return;
#else
        if(arithmetic) return;
#endif
        int src=home(stream.src),dst=home(stream.dst),index=home(loop.index);
        // Preserve read-after-write dependencies for overlapping arrays.
        if(src!=dst) {
            mov(AX,dst);rr(0x2b,AX,src);
            immediate(7,AX,arithmetic?64:32);
            branches.push_back({jump(Below),loop.body});
        }
        mov(AX,fuel);immediate(4,AX,-8);
        branches.push_back({jump(Equal),loop.body});
        int base=2+p.fpCount;
        // Complete legacy SSE reads before any upper lanes become live.
        for(size_t j=0;j<stream.steps.size();++j)
            fmov(base+j,fp(stream.steps[j].scalar,base+j));
        for(size_t j=0;j<stream.steps.size();++j)
            vex(2,0x19,base+j,0,base+j); // vbroadcastsd
        size_t start=offset();
        if(arithmetic) {
            for(int d:{0,1}) {
                vex(1,0x10,d,0,src,index);
                addressBytes(d,src,d*32,index,3);
            }
            int scalar=base;
            for(auto &step:stream.steps) {
                int op=step.op==Op::Add?0x58:step.op==Op::Sub?0x5c:step.op==Op::Mul?0x59:0x5e;
                for(int d:{0,1}) vex(1,op,d,step.scalarFirst?scalar:d,step.scalarFirst?d:scalar);
                ++scalar;
            }
            for(int d:{0,1}) {
                vex(1,0x11,d,0,dst,index);
                addressBytes(d,dst,d*32,index,3);
            }
        } else {
            for(int off:{0,32}) {
                mem(0x0f10,0,src,off,index,3,false);
                mem(0x0f10,1,src,off+16,index,3,false);
                mem(0x0f11,0,dst,off,index,3,false);
                mem(0x0f11,1,dst,off+16,index,3,false);
            }
        }
        immediate(0,index,8);
        rr(0x3b,index,AX);
        patch(jump(Below),start);
        if(arithmetic) {b(0xc5);b(0xf8);b(0x77);} // vzeroupper
        rr(0x3b,index,fuel);
        branches.push_back({jump(Equal),loop.end});
    }
    void endLoop(const Plan::Loop &loop) {
        int index=home(loop.index);
        rr(0x3b,index,fuel);
        branches.push_back({jump(Below),loop.body});
        if(!p.constant(loop.limit))patch(empty,bytes.size());
        mem(0x8b,fuel,call,offsetof(Call,fuel));
        rr(0x2b,fuel,index);
        immediate(5,fuel,1);
        fail(Below,BudgetError,p.f.code[loop.head]);
    }
    void select(const Instruction &yes,const Instruction &no) {
        bool store=yes.op==Op::Store;
        // XOR-zeroing here would overwrite the flags feeding CMOV.
        auto value=[&](int s,int tmp) {
            if(p.constant(s) && !p.loc[s].bits) {b(0xb8|tmp);word(0);return tmp;}
            return read(s,tmp);
        };
        int a=value(store?yes.dst:yes.a,AX),c=value(store?no.dst:no.a,DX);
        int d=store?DX:home(yes.dst,DX);
        // Select directly into an allocated destination. If the true
        // operand already lives there, move the false one conditionally.
        if(d==a) rr(0x0f40|(condition^1),d,c);
        else {mov(d,c);rr(0x0f40|condition,d,a);}
        if(store) {
            int ptr=read(yes.a),idx=read(yes.b,CX);
            mem(0x89,DX,ptr,p.displacement[&yes-p.f.code.data()],idx);
        } else write(yes.dst,d);
    }
    // MINSD/MAXSD disagree with libm for some NaNs and signed-zero ties.
    // UCOMISD sets ZF on both cases. Share one out-of-line call stub per
    // operation and preserve allocated registers only on those rare paths.
    void minmax(const Instruction &i,bool maximum) {
        fmov(0,fp(i.a));fmov(1,fp(i.b,1));
        b(0x66);rr(0x0f2e,0,1,false);
        b(0x74);b(6); // je call
        b(0xf2);rr(maximum?0x0f5f:0x0f5d,0,1,false);
        b(0xeb);b(5); // jmp done
        b(0xe8);slow[maximum].push_back(bytes.size());word(0);
        putfp(i.dst,0);
    }
    void mathStubs() {
        for(int maximum=0;maximum<2;++maximum) {
            if(slow[maximum].empty())continue;
            for(auto pos:slow[maximum])patch(pos,bytes.size());
            unsigned g=std::min(volatileGP,p.gpCount);
            int extra=shadow+8*(g+p.fpCount);
            if(!(extra&8))extra+=8; // return address at stub entry
            immediate(5,SP,extra);
            for(unsigned r=0;r<g;++r)mem(0x89,gp[r],SP,shadow+8*r);
            for(unsigned r=0;r<p.fpCount;++r)fpMem(true,2+r,SP,shadow+8*(g+r));
            imm(AX,(uintptr_t)(maximum?math_fmax:math_fmin));b(0xff);b(0xd0);
            for(unsigned r=0;r<p.fpCount;++r)fpMem(false,2+r,SP,shadow+8*(g+r));
            for(unsigned r=0;r<g;++r)mem(0x8b,gp[r],SP,shadow+8*r);
            immediate(0,SP,extra);b(0xc3);
        }
    }
    void helper(const Instruction &i) {
        const auto &site=p.f.calls[i.immediate];
        const auto &callee=p.callees[i.immediate];
        int child=base+p.outgoing*8,argv=child+sizeof(Call);
        for(size_t n=0;n<site.arguments.size();++n) {
            if(!callee.arguments[n]) continue;
            int s=site.arguments[n];
            if(p.floating(s))fpMem(true,fp(s),SP,argv+n*8);
            else mem(0x89,read(s),SP,argv+n*8);
        }
        if(callee.arguments.any()) {
            mem(0x8d,AX,SP,argv);mem(0x89,AX,SP,child+offsetof(Call,arguments));
        }
        if(callee.ticks)mem(0x89,fuel,SP,child+offsetof(Call,fuel));
        if(callee.cancel) {
            mem(0x8b,AX,call,offsetof(Call,cancel));mem(0x89,AX,SP,child+offsetof(Call,cancel));
        }
        mem(0x8d,arg,SP,child);imm(AX,callee.entry);b(0xff);b(0xd0);
        if(callee.ticks)mem(0x8b,fuel,SP,child+offsetof(Call,fuel));
        rr(0x85,AX,AX,false);
        size_t ok=jump(Equal);
        mem(0x8b,CX,SP,child+offsetof(Call,error_line));
        mem(0x89,CX,call,offsetof(Call,error_line));
        epilogue(); // propagate status in eax without publishing a result
        patch(ok,bytes.size());
        if(i.dst>=0) {
            int d=home(i.dst);
            if(p.floating(i.dst)) {fpMem(false,d,SP,child+offsetof(Call,result));putfp(i.dst,d);}
            else {mem(0x8b,d,SP,child+offsetof(Call,result));write(i.dst,d);}
        }
    }
    void instruction(const Instruction &i,bool fused) {
        switch(i.op) {
        case Op::Call:helper(i);break;
        case Op::LocalZero: throw std::runtime_error("unlowered kernel instruction");
        case Op::Constant:
            if(i.type==Type::F64) {
                int d=home(i.dst);
                if(!i.immediate)rr(0x0f57,d,d,false);
                else literal(0x0f10,d,i.immediate);
                putfp(i.dst,d);
            } else {imm(AX,i.immediate);write(i.dst,AX);}
            break;
        case Op::Copy:
            if(i.type==Type::F64)putfp(i.dst,fp(i.a,home(i.dst)));
            else write(i.dst,read(i.a,home(i.dst)));
            break;
        case Op::LocalAddress: {
            int d=home(i.dst);mem(0x8d,d,SP,stack((int)i.immediate));write(i.dst,d);break;
        }
        case Op::ElementAddress:case Op::Load:case Op::LoadByte:case Op::Store:memory(i);break;
        case Op::Add:case Op::Sub:case Op::Mul:case Op::Div:case Op::Rem:arithmetic(i);break;
        case Op::Math: {
            const auto &spec=math_builtin(i.immediate);
            if(spec.binary==math_fmin || spec.binary==math_fmax) {
                minmax(i,spec.binary==math_fmax);break;
            }
            if(spec.unary==math_sqrt) {
                int d=home(i.dst),a=fp(i.a);
                b(0xf2);rr(0x0f51,d,a,false);putfp(i.dst,d);break;
            }
            if(spec.unary==math_fabs) {
                int d=home(i.dst);
                fromfp(AX,fp(i.a));rr(0x0fba,6,AX);b(63);
                tofp(d,AX);putfp(i.dst,d);break;
            }
            if(unsigned mode=roundingInstruction(i.immediate)) {
                int d=home(i.dst),a=fp(i.a);
                b(0x66);rex(false,d,a);b(0x0f);b(0x3a);b(0x0b);
                b(0xc0|((d&7)<<3)|(a&7));b(mode);
                putfp(i.dst,d);break;
            }
            fmov(0,fp(i.a));if(spec.binary)fmov(1,fp(i.b,1));
            imm(AX,spec.unary?(uintptr_t)spec.unary:spec.binary?(uintptr_t)spec.binary:(uintptr_t)spec.predicate);
            b(0xff);b(0xd0);
            if(spec.predicate) {rr(0x0fb6,AX,AX,false);write(i.dst,AX);}
            else putfp(i.dst,0);
            break;
        }
        case Op::Neg:
            if(i.type==Type::F64) {
                fromfp(AX,fp(i.a));rr(0x0fba,7,AX);b(63);
                int d=home(i.dst);tofp(d,AX);putfp(i.dst,d);
            } else {int d=home(i.dst);mov(d,read(i.a));rr(0xf7,3,d);write(i.dst,d);}
            break;
        case Op::Eq:case Op::Ne:case Op::Lt:case Op::Le:case Op::Gt:case Op::Ge:compare(i,fused);break;
        case Op::Bounds: {
            int a=read(i.a);
            if(i.b<0)immediate(7,a,(int)i.immediate);
            else rr(0x3b,a,read(i.b,CX));
            fail(Below^1,BoundsError,i);break;
        }
        case Op::JumpFalse:case Op::Require:
            if(i.type==Type::I64) {
                int a=read(i.a);
                if(i.b>=0 && p.loc[i.b].bits) {
                    uint64_t delta=0-p.loc[i.b].bits;
                    if(delta==(uint64_t)(int64_t)(int32_t)delta) mem(0x8d,AX,a,(int32_t)delta);
                    else {mov(AX,a);rr(0x2b,AX,read(i.b,CX));}
                    a=AX;
                }
                immediate(7,a,(int)i.immediate);condition=Below;
            }
            else if(!fused) {int a=read(i.a);rr(0x85,a,a);condition=NotEqual;}
            if(i.op==Op::Require)fail(condition^1,RequirementError,i);
            else branches.push_back({jump(condition^1),(size_t)i.immediate});
            break;
        case Op::Tick:
            immediate(5,fuel,1);fail(Below,BudgetError,i);
            if(p.f.needs_cancel) {
                mem(0x8b,AX,call,offsetof(Call,cancel));rr(0x85,AX,AX);size_t done=jump(Equal);
                mem(0x83,7,AX);b(0);fail(NotEqual,CancelledError,i);patch(done,bytes.size());
            }
            break;
        case Op::Jump:branches.push_back({jump(),(size_t)i.immediate});break;
        case Op::Return:
            if(i.type==Type::F64)fpMem(true,fp(i.a),call,offsetof(Call,result));
            else if(i.type!=Type::Void)mem(0x89,read(i.a),call,offsetof(Call,result));
            imm(AX,Success);epilogue();break;
        }
    }
};
}

std::vector<unsigned char> emit(Plan &p) {
    p.foldAddresses();
    p.allocate(sizeof(gp)/sizeof(*gp),fpRegisters,volatileGP,fpRegisters);
    Emitter e(p);
    e.foldLoads();
    e.prologue();
    std::vector<size_t> labels;
    for(size_t pc=0;pc<p.f.code.size();++pc) {
        labels.push_back(e.bytes.size());
        emitInstruction(e,p,pc);
    }
    labels.push_back(e.bytes.size());
    e.imm(AX,RequirementError);e.epilogue();
    for(const auto &fix:e.branches)e.patch(fix.offset,labels.at(fix.target));
    for(const auto &err:e.failures) {
        e.patch(err.offset,e.bytes.size());
        if(err.status==BudgetError)e.imm(e.fuel,0);
        e.imm(AX,(uint64_t(err.function)<<32)|uint32_t(err.line));
        e.mem(0x89,AX,e.call,offsetof(Call,error_line));
        e.imm(AX,err.status);e.epilogue();
    }
    e.mathStubs();
    e.emitLiterals();
    if(e.bytes.size()>1024*1024)throw std::runtime_error("kernel code size limit exceeded");
    return std::move(e.bytes);
}
}} // namespace sqkernel::native
