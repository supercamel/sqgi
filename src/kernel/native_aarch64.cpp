// Linux AArch64 kernel lowering. x0 is the leaf Call pointer, x1..3 and
// x16 are scratch. x18 is platform-reserved. Preserve d8..15 across calls.
#include "native.h"
#include "math.h"
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <map>

namespace sqkernel { namespace native {
unsigned roundingInstruction(size_t builtin) {
    auto fn=math_builtin(builtin).unary;
    if(fn==math_ceil) return 0x1e64c000;  // frintp
    if(fn==math_floor) return 0x1e654000; // frintm
    if(fn==math_trunc) return 0x1e65c000; // frintz
    if(fn==math_round) return 0x1e664000; // frinta, ties away from zero
    return 0;
}
namespace {
enum { EQ=0, NE=1, HS=2, LO=3, MI=4, LS=9, GE=10, LT=11, GT=12, LE=13, SP=31 };
constexpr unsigned volatileGP=12;
struct Emitter {
    Plan &p;
    std::vector<uint32_t> words;
    std::vector<std::pair<size_t,uint64_t>> literals;
    std::map<uint64_t,int> loopInts,loopFloats;
    struct Fix {size_t offset,target;};
    struct Failure {size_t offset;Status status;int line,function;};
    std::vector<Fix> branches;
    std::vector<Failure> failures;
    std::vector<int> saved;
    int call, fuel, frame=0, condition=0, savedFP=0;

    explicit Emitter(Plan &plan):p(plan),call(p.calls?19:0),fuel(p.calls?20:17) {}
    void word(uint32_t v) {words.push_back(v);}
    void reg(uint32_t op,int d,int a,int b=0) {word(op|d|(a<<5)|(b<<16));}
    void imm(int d,uint64_t v) {
        if(~v<=65535) {
            word(0x92800000u|((uint32_t)~v<<5)|d); // movn
            return;
        }
        // A full-width reciprocal or helper address can otherwise take
        // three or four dependent MOVZ/MOVK instructions.
        if(v>>32 && (v&65535) && ((v>>16)&65535)) {
            literals.emplace_back(words.size(),v);
            word(0x58000000u|d); // ldr X, literal
            return;
        }
        bool start=true;
        for(unsigned part=0;part<4;++part) {
            unsigned x=(v>>(part*16))&65535;
            if(x || (!v && start)) {
                word((start?0xd2800000u:0xf2800000u)|(part<<21)|(x<<5)|d);
                start=false;
            }
        }
    }
    void mov(int d,int s) {if(d!=s)reg(0xaa0003e0,d,0,s);}
    void fmov(int d,int s) {if(d!=s)reg(0x1e604000,d,s);}
    void memory(bool store,bool fp,int d,int ptr,int offset) {
        reg((fp?0xfd000000u:0xf9000000u)|(store?0:0x400000)|((offset/8)<<10),d,ptr);
    }
    // LDP/STP use a signed seven-bit offset in cells. Larger frames
    // still fit the ordinary unsigned single-register addressing mode.
    void pair(bool store,bool fp,int a,int b,int ptr,int offset) {
        if(offset>63*8) {
            memory(store,fp,a,ptr,offset);
            memory(store,fp,b,ptr,offset+8);
            return;
        }
        word((fp?0x6d000000u:0xa9000000u)|(store?0:0x400000)|
             ((offset/8)<<15)|(b<<10)|(ptr<<5)|a);
    }
    void frameRegisters(bool store) {
        size_t s=0;
        int offset=p.frameSlots*8;
        for(;p.calls && s+1<saved.size();s+=2) pair(store,false,saved[s],saved[s+1],SP,offset+s*8);
        for(;s<saved.size();++s) memory(store,false,saved[s],SP,offset+s*8);
        offset+=saved.size()*8;
        int r=0;
        for(;p.calls && r+1<savedFP;r+=2) pair(store,true,8+r,9+r,SP,offset+r*8);
        for(;r<savedFP;++r) memory(store,true,8+r,SP,offset+r*8);
    }
    static int gp(int n) {return n<(int)volatileGP?4+n:21+n-volatileGP;}
    int home(int s,int tmp=1) const {
        int r=p.loc[s].reg;
        return r<0?tmp:!p.floating(s)?gp(r):r<6?2+r:r<22?16+r-6:8+r-22;
    }
    int read(int s,int tmp=1) {
        if(p.loc[s].reg>=0)return home(s);
        if(p.constant(s))return integerConstant(p.loc[s].bits,tmp);
        else memory(false,false,tmp,SP,p.loc[s].stack*8);
        return tmp;
    }
    int integerConstant(uint64_t bits,int tmp) {
        auto it=loopInts.find(bits);
        if(it!=loopInts.end()) return it->second;
        imm(tmp,bits);
        return tmp;
    }
    int fp(int s,int tmp=0) {
        if(p.loc[s].reg>=0)return home(s);
        if(p.constant(s)) {
            uint64_t bits=p.loc[s].bits;
            auto it=loopFloats.find(bits);
            if(it!=loopFloats.end()) return it->second;
            unsigned exponent=(bits>>52)&2047;
            if(!bits)reg(0x9e670000,tmp,31);
            else if(exponent>=1020 && exponent<=1027 && !(bits&((uint64_t(1)<<48)-1))) {
                // FMOV immediate encodes a sign, a three-bit exponent
                // and four explicit significand bits.
                unsigned imm8=((bits>>63)<<7)|((exponent<1024)<<6)|((bits>>48)&63);
                word(0x1e601000|(imm8<<13)|tmp);
            } else {
                literals.emplace_back(words.size(),bits);
                word(0x5c000000|tmp); // ldr D, literal
            }
        } else memory(false,true,tmp,SP,p.loc[s].stack*8);
        return tmp;
    }
    void write(int s,int r) {
        if(p.loc[s].reg<0)memory(true,p.floating(s),r,SP,p.loc[s].stack*8);
        else if(p.floating(s))fmov(home(s),r);
        else mov(home(s),r);
    }
    size_t jump(int cc=-1) {
        auto pos=words.size();
        word(cc<0?0x14000000u:0x54000000u|cc);
        return pos;
    }
    void patch(size_t pos,size_t dest) {
        int64_t diff=(int64_t)dest-(int64_t)pos;
        if((words[pos]&0xff000000)==0x14000000) words[pos]|=(uint32_t)diff&0x3ffffff;
        else {
            if(diff<-(1<<18) || diff>=(1<<18))throw std::runtime_error("kernel branch out of range");
            words[pos]|=((uint32_t)diff&0x7ffff)<<5;
        }
    }
    void fail(int cc,Status status,const Instruction &i) {
        failures.push_back({jump(cc),status,i.line,i.function});
    }
    // Keep frequently rematerialized constants in unused caller-saved
    // registers. Restrict this to leaves so no call can clobber them.
    void cacheLoopConstants() {
        if(p.calls || !p.ticks) return;
        std::map<uint64_t,int> integers,floats;
        size_t head=p.f.code.size();
        const auto &code=p.f.code;
        for(size_t pc=code.size();pc--;) {
            const auto &i=code[pc];
            if(p.skip[pc]) continue;
            if(pc<head) head=code.size();
            if(i.op==Op::Jump && i.immediate<pc) head=std::min(head,(size_t)i.immediate);
            if(pc<head) continue;
            // A selection still consumes both values after its original
            // stores or copies have been marked as skipped.
            const auto &choice=p.selections[pc];
            if(choice.yes) {
                for(size_t n:{choice.yes,choice.no}) {
                    const auto &arm=code[n];
                    int s=arm.op==Op::Store?arm.dst:arm.a;
                    if(p.constant(s) && p.loc[s].bits) ++integers[p.loc[s].bits];
                }
            }
            if(p.fastDivide[pc]) {
                unsigned d=(unsigned)p.loc[i.b].bits;
                Reciprocal inv(d);
                if(inv.multiplier) {
                    integers[inv.multiplier]+=4;
                    if(i.op==Op::Rem) integers[d]+=2;
                }
            }
            if(i.op==Op::Store && p.constant(i.dst) && !p.floating(i.dst) && p.loc[i.dst].bits)
                ++integers[p.loc[i.dst].bits];
            if(i.type==Type::F64 && i.op>=Op::Add && i.op<=Op::Ge) {
                for(int s:{i.a,i.b}) if(p.constant(s) && p.loc[s].bits)
                    ++floats[p.loc[s].bits];
            }
        }
        auto ranked=[](const std::map<uint64_t,int> &counts) {
            std::vector<std::pair<int,uint64_t>> order;
            for(auto &entry:counts) order.emplace_back(entry.second,entry.first);
            std::sort(order.rbegin(),order.rend());
            return order;
        };
        unsigned next=p.gpCount;
        for(auto entry:ranked(integers)) {
            if(next>=volatileGP) break;
            if(entry.first==1 && entry.second<=65535) continue;
            int r=gp(next++);
            imm(r,entry.second);
            loopInts[entry.second]=r;
        }
        next=p.fpCount;
        for(auto entry:ranked(floats)) {
            if(next>=22) break;
            int r=next<6?2+next:16+next-6;
            ++next;
            literals.emplace_back(words.size(),entry.second);
            word(0x5c000000|r);
            loopFloats[entry.second]=r;
        }
    }
    void prologue() {
        if(p.calls) {
            saved={19,30};
            if(p.ticks)saved.push_back(20);
        }
        for(unsigned r=volatileGP;r<p.gpCount;++r)saved.push_back(gp(r));
        if(p.fpCount>22)savedFP=p.fpCount-22;
        frame=((p.frameSlots+(int)saved.size()+savedFP)*8+15)&~15;
        if(frame>=4096) throw std::runtime_error("kernel frame out of range");
        if(frame)reg(0xd1000000|(frame<<10),SP,SP);
        frameRegisters(true);
        mov(call,0);
        if(p.ticks)memory(false,false,fuel,call,offsetof(Call,fuel));
        if(p.arguments.any())memory(false,false,3,call,offsetof(Call,arguments));
        const size_t count=p.f.argument_slots();
        for(size_t s=0;s<count;++s)if(p.arguments[s]) {
            int d=home(s);
            if(p.calls && s+1<count && p.arguments[s+1] && p.floating(s)==p.floating(s+1)) {
                int other=home(s+1,p.floating(s)?0:2);
                pair(false,p.floating(s),d,other,3,s*8);
                write(s,d);write(s+1,other);
                ++s;
            } else {memory(false,p.floating(s),d,3,s*8);write(s,d);}
        }
        cacheLoopConstants();
    }
    void epilogue(int status) {
        if(p.ticks)memory(true,false,fuel,call,offsetof(Call,fuel));
        if(status>=0)imm(0,status);
        frameRegisters(false);
        if(frame)reg(0x91000000|(frame<<10),SP,SP);
        word(0xd65f03c0);
    }
    void arithmetic(const Instruction &i) {
        int d=home(i.dst);
        if(i.type==Type::F64) {
            int a=fp(i.a),b=fp(i.b,1);
            reg(i.op==Op::Add?0x1e602800:i.op==Op::Sub?0x1e603800:
                i.op==Op::Mul?0x1e600800:0x1e601800,d,a,b);
        } else {
            int a=read(i.a);
            const int divisionShift=(i.op==Op::Div || i.op==Op::Rem)?p.divisionShift(i.b):-1;
            if(p.fastDivide[&i-p.f.code.data()]) {
                unsigned divisor=(unsigned)p.loc[i.b].bits;
                Reciprocal inv(divisor);
                int q=a;
                if(inv.multiplier) {
                    reg(0x9bc07c00,3,a,integerConstant(inv.multiplier,2)); // umulh
                    q=3;
                }
                if(i.op==Op::Rem) {
                    if(!inv.multiplier) {
                        if(!inv.shift) mov(d,31);
                        else reg(0xd3400000|((inv.shift-1)<<10),d,a); // ubfx
                    } else {
                        reg(0xd340fc00|(inv.shift<<16),3,q); // lsr
                        reg(0x9b008000|(a<<10),d,3,integerConstant(divisor,2)); // msub
                    }
                } else reg(0xd340fc00|(inv.shift<<16),d,q);
            } else if(divisionShift>=0) {
                const unsigned shift=divisionShift;
                if(!shift) mov(d,i.op==Op::Rem?31:a);
                else {
                    // Add the low shift bits of the sign mask before ASR.
                    int sign=a;
                    if(shift>1) {reg(0x937ffc00,3,a);sign=3;}
                    reg(0x8b400000|((64-shift)<<10),3,a,sign);
                    reg(0x9340fc00|(shift<<16),i.op==Op::Rem?3:d,3);
                    if(i.op==Op::Rem) reg(0xcb000000|(shift<<10),d,a,3);
                }
            } else if((i.op==Op::Add || i.op==Op::Sub) && p.constant(i.b) && p.loc[i.b].bits<4096) {
                reg((i.op==Op::Add?0x91000000u:0xd1000000u)|(p.loc[i.b].bits<<10),d,a);
            } else if(i.op==Op::Mul && p.constant(i.b) && p.loc[i.b].bits &&
                      !(p.loc[i.b].bits&(p.loc[i.b].bits-1))) {
                unsigned shift=__builtin_ctzll(p.loc[i.b].bits);
                reg(0xd3400000|(((64-shift)&63)<<16)|((63-shift)<<10),d,a);
            } else if(i.op==Op::Mul && p.constant(i.b) &&
                      (p.loc[i.b].bits==3 || p.loc[i.b].bits==5 || p.loc[i.b].bits==9)) {
                int shift=p.loc[i.b].bits==3?1:p.loc[i.b].bits==5?2:3;
                reg(0x8b000000|(shift<<10),d,a,a);
            } else {
                int b=read(i.b,2);
                if(i.op==Op::Div || i.op==Op::Rem) {
                    reg(0xf100001f,0,b);fail(EQ,ArithmeticError,i);
                    if(i.op==Op::Div) {
                        reg(0xb100041f,0,b); // cmn divisor,#1
                        size_t normal=jump(NE);
                        imm(3,uint64_t(1)<<63);reg(0xeb00001f,0,a,3);
                        fail(EQ,ArithmeticError,i);patch(normal,words.size());
                        reg(0x9ac00c00,d,a,b);
                    } else {
                        // sdiv wraps INT64_MIN/-1, so the remainder is zero.
                        reg(0x9ac00c00,3,a,b);
                        reg(0x9b008000|(a<<10),d,3,b);
                    }
                } else reg(i.op==Op::Add?0x8b000000:i.op==Op::Sub?0xcb000000:0x9b007c00,d,a,b);
            }
        }
        write(i.dst,d);
    }
    void compare(const Instruction &i,bool fused) {
        bool floating=i.type==Type::F64;
        if(floating) {
            int a=fp(i.a);
            if(p.constant(i.b) && !(p.loc[i.b].bits<<1)) reg(0x1e602008,0,a); // fcmp D, #0.0
            else reg(0x1e602000,0,a,fp(i.b,1));
        } else {
            int a=read(i.a);
            if(p.constant(i.b) && p.loc[i.b].bits<4096)reg(0xf100001f|(p.loc[i.b].bits<<10),0,a);
            else reg(0xeb00001f,0,a,read(i.b,2));
        }
        // FCMP sets NZCV=0011 on unordered inputs. MI and LS exclude NaNs.
        condition=i.op==Op::Eq?EQ:i.op==Op::Ne?NE:i.op==Op::Lt?(floating?MI:LT):
                  i.op==Op::Le?(floating?LS:LE):i.op==Op::Gt?GT:GE;
        if(!fused) {
            int d=home(i.dst);
            word(0x1a9f07e0|((condition^1)<<12)|d);
            write(i.dst,d);
        }
    }
    // Combine adjacent constant field initializers into STP pairs. Each
    // intervening index add must die at its store. Stop at any other work,
    // including guards, or at a possible entry into the middle of the run.
    size_t storeGroup(size_t pc) {
        const auto &code=p.f.code;
        const auto &first=code[pc];
        if(p.skip[pc] || p.scanOffset[pc]>=0 || !p.constant(first.dst)) return pc;
        auto next=[&](size_t n) {
            while(++n<code.size() && !p.target(n) && p.skip[n]) {}
            return n<code.size() && !p.target(n) && !p.skip[n]?n:code.size();
        };
        uint64_t values[64];
        values[0]=p.loc[first.dst].bits;
        size_t n=1,last=pc;
        while(n<64) {
            size_t j=next(last);
            if(j==code.size()) break;
            const auto &add=code[j];
            if(add.op!=Op::Add || add.type!=Type::I64 || add.a!=first.b ||
               !p.constant(add.b) || p.loc[add.b].bits!=n || !p.singleUse[add.dst]) break;
            size_t k=next(j);
            if(k==code.size()) break;
            const auto &store=code[k];
            if(store.op!=Op::Store || store.a!=first.a || store.b!=add.dst ||
               !p.constant(store.dst) || p.scanOffset[k]>=0) break;
            values[n++]=p.loc[store.dst].bits;
            last=k;
        }
        if(n<2) return pc;
        int base=read(first.a),index=read(first.b,2);
        reg(0x8b000c00,1,base,index); // add x1, base, index, lsl #3
        for(size_t j=0;j<n;j+=2) {
            int a=values[j]?integerConstant(values[j],2):31;
            if(j+1==n) {memory(true,false,a,1,j*8);break;}
            int b=values[j+1]==values[j]?a:values[j+1]?integerConstant(values[j+1],3):31;
            word(0xa9000000u|(j<<15)|(b<<10)|(1<<5)|a);
        }
        return last;
    }
    void access(const Instruction &i) {
        int a=read(i.a),d=home(i.dst);
        bool store=i.op==Op::Store,floating=i.type==Type::F64;
        if(store && p.constant(i.dst) && !p.loc[i.dst].bits) {d=31;floating=false;}
        else if(store)d=floating?fp(i.dst):read(i.dst,3);
        if(i.op==Op::LoadByte)reg(0x38606800,d,a,read(i.b,2));
        else if(i.op==Op::ElementAddress)reg(0x8b000c00,d,a,read(i.b,2));
        else if(p.constant(i.b) && p.loc[i.b].bits<4096)memory(store,floating,d,a,p.loc[i.b].bits*8);
        else reg((floating?0xfc207800u:0xf8207800u)|(store?0:0x400000),d,a,read(i.b,2));
        if(!store)write(i.dst,d);
    }
    size_t empty=0;
    void startScan(int ptr) {mov(16,read(ptr,16));}
    void alignScan() {while(words.size()%8)word(0xd503201f);}
    void bumpScan(int stride) {reg(0x91000000|(stride<<10),16,16);}
    void scanStore(const Instruction &i,int off) {
        if(p.constant(i.dst) && !p.loc[i.dst].bits) {memory(true,false,31,16,off);return;}
        bool floating=i.type==Type::F64;
        memory(true,floating,floating?fp(i.dst):read(i.dst),16,off);
    }
    void advanceScan(int index,int stride) {
        bumpScan(stride);
        reg(0x91001000,home(index),home(index));
    }
    void copyIndex(int dst,int index,int add) {
        int d=home(dst);
        reg(0x91000000|(add<<10),d,home(index));
        write(dst,d);
    }
    void scanLoad(int dst,int off) {
        int d=home(dst);
        memory(false,p.floating(dst),d,16,off);
        write(dst,d);
    }
    size_t offset() const {return words.size();}
    size_t reserveFuel(int charge) {reg(0xf1000000|(charge<<10),fuel,fuel);return jump(LO);}
    void restoreFuel(int charge) {reg(0x91000000|(charge<<10),fuel,fuel);}
    void repeat(const Plan::Loop &loop,size_t start) {
        reg(0xf100001f|(p.loc[loop.limit].bits<<10),0,home(loop.index));
        patch(jump(LO),start);
    }
    void fill(const Plan::Loop &loop) {
        const auto &store=p.f.code[loop.fill];
        int n=(int)p.loc[loop.limit].bits;
        int ptr=read(store.a);
        bool zero=p.constant(store.dst) && !p.loc[store.dst].bits;
        bool floating=store.type==Type::F64 && !zero;
        int value=zero?31:floating?fp(store.dst):read(store.dst,2);
        // STP Xt, Xt or STP Dt, Dt. The signed cell offset fits for n<=64.
        for(int j=0;j+1<n;j+=2)
            word((floating?0x6d000000u:0xa9000000u)|(j<<15)|(value<<10)|(ptr<<5)|value);
        if(n&1)memory(true,floating,value,ptr,8*(n-1));
        if(loop.liveIndex)imm(home(loop.index),n);
    }
    void beginLoop(const Plan::Loop &loop) {
        memory(true,false,fuel,call,offsetof(Call,fuel));
        int limit=read(loop.limit);
        if(!p.constant(loop.limit)) {
            reg(0xf100001f,0,limit);
            empty=jump(LE);
        }
        reg(0xeb00001f,0,fuel,limit);
        reg(0x9a800000|(LO<<12),fuel,fuel,limit);
        reg(0xf100001f,0,fuel);
        fail(EQ,BudgetError,p.f.code[loop.head]);
    }
    void transfer(const Plan::Transfer &t) {
        std::vector<size_t> slow;
        const bool copy=t.src.base>=0;
        const int index=home(t.index);
        // x1 = trip count, x2 = destination, x3 = optional source.
        reg(0xeb000000,1,read(t.limit),index);
        slow.push_back(jump(LE));
        reg(0xeb00001f,0,fuel,1);
        slow.push_back(jump(LS)); // includes the final condition tick
        auto address=[&](const Plan::Span &s,int ptr) {
            int end=read(t.limit,ptr);
            if(s.offset>=0) {
                reg(0x8b000000,ptr,end,home(s.offset));
                end=ptr;
            }
            // count <= end <= length proves the whole span, including
            // the first subscript after a possibly wrapping offset add.
            if(s.offset>=0 || s.length!=t.limit) {
                reg(0xeb00001f,0,end,home(s.length));
                slow.push_back(jump(LS^1));
            }
            reg(0xeb000000,ptr,end,1);
            slow.push_back(jump(LO));
            reg(0x8b000c00,ptr,home(s.base),ptr);
        };
        address(t.dst,2);
        if(copy) {
            address(t.src,3);
            reg(0xcb000000,16,2,3);
            word(0xf100821f); // cmp x16, #32
            slow.push_back(jump(LO));
        } else if(p.floating(t.value)) reg(0x4e080400,0,fp(t.value));
        else reg(0x4e080c00,0,read(t.value,3)); // dup v0.2d, Xn
        reg(0xcb000000,fuel,fuel,1);
        reg(0xd1000400,fuel,fuel);
        if(t.liveIndex) mov(index,read(t.limit,16));
        auto pair=[&] {
            if(copy) word(0xacc10460); // ldp q0, q1, [x3], #32
            word(copy?0xac810440:0xac810040); // stp q0, q1/q0, [x2], #32
        };
        word(0xf1002021); // subs x1, x1, #8
        size_t tail=jump(LO),start=offset();
        pair();pair();
        word(0xf1002021);
        patch(jump(HS),start);
        patch(tail,offset());
        // The final borrow leaves the low three count bits intact.
        word(0xf27e003f); // tst x1, #4
        auto skip=jump(EQ);
        pair();
        patch(skip,offset());
        word(0xf27f003f); // tst x1, #2
        skip=jump(EQ);
        if(copy) word(0x3cc10460); // ldr q0, [x3], #16
        word(0x3c810440); // str q0, [x2], #16
        patch(skip,offset());
        word(0xf240003f); // tst x1, #1
        branches.push_back({jump(EQ),t.exit});
        if(copy) memory(false,true,0,3,0);
        memory(true,true,0,2,0);
        branches.push_back({jump(),t.exit});
        for(auto pos:slow) patch(pos,offset());
    }
    void vectorPrefix(const Plan::Loop &loop,const Plan::Stream &stream) {
        if(!stream.steps.empty() && p.fpCount+loopFloats.size()+stream.steps.size()>22) return;
        int src=home(stream.src),dst=home(stream.dst),index=home(loop.index);
        // We read four cells before storing them. A nearby destination
        // ahead of the input must observe earlier stores in scalar order.
        if(src!=dst) {
            reg(0xcb000000,1,dst,src);
            reg(0xf100801f,0,1);
            branches.push_back({jump(LO),loop.body});
        }
        reg(0xf27df000,1,fuel); // ands x1, fuel, #-8
        branches.push_back({jump(EQ),loop.body});
        int scalar=31;
        for(auto &step:stream.steps) {
            reg(0x4e080400,scalar,fp(step.scalar)); // dup Vd.2d, Vn.d[0]
            --scalar;
        }
        size_t start=offset();
        reg(0x8b000c00,2,src,index);
        reg(0x8b000c00,3,dst,index);
        for(unsigned off:{0u,1u<<16}) {
            word(0xad400440|off); // ldp q0, q1, [x2, #offset]
            scalar=31;
            for(auto &step:stream.steps) {
                uint32_t op=step.op==Op::Add?0x4e60d400:step.op==Op::Sub?0x4ee0d400:
                            step.op==Op::Mul?0x6e60dc00:0x6e60fc00;
                for(int d:{0,1}) reg(op,d,step.scalarFirst?scalar:d,step.scalarFirst?d:scalar);
                --scalar;
            }
            word(0xad000460|off); // stp q0, q1, [x3, #offset]
        }
        reg(0x91002000,index,index);
        reg(0xeb00001f,0,index,1);
        patch(jump(LO),start);
        reg(0xeb00001f,0,index,fuel);
        branches.push_back({jump(EQ),loop.end});
    }
    void endLoop(const Plan::Loop &loop) {
        int index=home(loop.index);
        reg(0xeb00001f,0,index,fuel);
        branches.push_back({jump(LO),loop.body});
        if(!p.constant(loop.limit))patch(empty,words.size());
        memory(false,false,fuel,call,offsetof(Call,fuel));
        reg(0xcb000000,fuel,fuel,index);
        reg(0xf1000400,fuel,fuel);
        fail(LO,BudgetError,p.f.code[loop.head]);
    }
    // Lower "if (test) acc += value" only when both operands are already
    // in registers. A speculative FADD preserves the comparison flags and
    // FloatingState isolates its FP flags. FCSEL preserves all bits of acc
    // on the false path, including the sign of zero and NaN payloads.
    void selectUpdates(const Plan::Writebacks &writebacks) {
        const auto &code=p.f.code;
        for(size_t pc=0;pc<code.size();++pc) {
            const auto &guard=code[pc];
            if(guard.op!=Op::JumpFalse || p.skip[pc] || !p.fused[pc] || p.selections[pc].yes) continue;
            size_t end=guard.immediate;
            auto next=[&](size_t n) {
                while(++n<end && p.skip[n] && !p.target(n)) {
                    const auto &i=code[n];
                    if(i.op!=Op::Copy && i.op!=Op::Constant &&
                       !(i.op==Op::Jump && i.immediate==n+1)) break;
                }
                return n;
            };
            size_t op=next(pc),put=next(op);
            if(put>=end || next(put)!=end || p.target(op) || p.target(put) ||
               p.skip[op] || p.skip[put]) continue;
            const auto &x=code[op],&save=code[put];
            if(x.op!=Op::Add || x.type!=Type::F64 || !p.singleUse[x.dst] ||
               save.op!=Op::Copy || save.a!=x.dst || save.dst!=x.a ||
               p.loc[x.a].reg<0 || p.loc[x.b].reg<0) continue;
            auto store=writebacks.upper_bound(pc);
            if(store!=writebacks.end() && store->first<end) continue;
            p.selections[pc]={op,put};
            p.skip[op]=p.skip[put]=true;
        }
    }
    void select(const Instruction &yes,const Instruction &no) {
        if(yes.op==Op::Add) {
            int acc=home(yes.a);
            reg(0x1e602800,0,acc,home(yes.b));
            reg(0x1e600c00|(condition<<12),acc,0,acc); // fcsel
            return;
        }
        bool store=yes.op==Op::Store;
        auto value=[&](int s,int tmp){return p.constant(s) && !p.loc[s].bits?31:read(s,tmp);};
        int a=value(store?yes.dst:yes.a,1),b=value(store?no.dst:no.a,2);
        int d=store?3:home(yes.dst);
        reg(0x9a800000|(condition<<12),d,a,b);
        if(store) {
            int ptr=read(yes.a),idx=read(yes.b,2);
            reg(0xf8207800,3,ptr,idx);
        } else write(yes.dst,d);
    }
    void helper(const Instruction &i) {
        const auto &site=p.f.calls[i.immediate];
        const auto &callee=p.callees[i.immediate];
        int child=p.outgoing*8,argv=child+sizeof(Call);
        for(size_t n=0;n<site.arguments.size();++n) {
            if(!callee.arguments[n]) continue;
            int s=site.arguments[n];
            bool floating=p.floating(s);
            int a=floating?fp(s):read(s);
            if(n+1<site.arguments.size() && callee.arguments[n+1] &&
               p.floating(site.arguments[n+1])==floating) {
                int t=site.arguments[n+1];
                pair(true,floating,a,floating?fp(t,1):read(t,2),SP,argv+n*8);
                ++n;
            } else memory(true,floating,a,SP,argv+n*8);
        }
        if(callee.arguments.any()) {
            reg(0x91000000|(argv<<10),1,SP);
            memory(true,false,1,SP,child+offsetof(Call,arguments));
        }
        if(callee.ticks)memory(true,false,fuel,SP,child+offsetof(Call,fuel));
        if(callee.cancel) {
            memory(false,false,1,call,offsetof(Call,cancel));
            memory(true,false,1,SP,child+offsetof(Call,cancel));
        }
        reg(0x91000000|(child<<10),0,SP);
        imm(16,callee.entry);word(0xd63f0200);
        if(callee.ticks)memory(false,false,fuel,SP,child+offsetof(Call,fuel));
        reg(0xf100001f,0,0);
        size_t ok=jump(EQ);
        memory(false,false,1,SP,child+offsetof(Call,error_line));
        memory(true,false,1,call,offsetof(Call,error_line));
        epilogue(-1); // preserve status in w0
        patch(ok,words.size());
        if(i.dst>=0) {
            int d=home(i.dst);
            memory(false,p.floating(i.dst),d,SP,child+offsetof(Call,result));
            write(i.dst,d);
        }
    }
    void instruction(const Instruction &i,bool fused) {
        switch(i.op) {
        case Op::Call:helper(i);break;
        case Op::LocalZero:throw std::runtime_error("unlowered kernel instruction");
        case Op::Constant:
            if(i.type==Type::F64) {
                int d=home(i.dst);
                if(i.immediate)imm(1,i.immediate);
                reg(0x9e670000,d,i.immediate?1:31);
                write(i.dst,d);
            } else {imm(1,i.immediate);write(i.dst,1);}
            break;
        case Op::Copy:write(i.dst,i.type==Type::F64?fp(i.a,home(i.dst)):read(i.a,home(i.dst)));break;
        case Op::LocalAddress: {
            int d=home(i.dst);reg(0x91000000|(p.loc[i.immediate].stack<<13),d,SP);write(i.dst,d);break;
        }
        case Op::ElementAddress:case Op::Load:case Op::LoadByte:case Op::Store:access(i);break;
        case Op::Add:case Op::Sub:case Op::Mul:case Op::Div:case Op::Rem:arithmetic(i);break;
        case Op::Math: {
            const auto &spec=math_builtin(i.immediate);
            if(spec.binary==math_fmin || spec.binary==math_fmax) {
                int a=fp(i.a),b=fp(i.b,1),d=home(i.dst);
                reg(spec.binary==math_fmin?0x1e607800:0x1e606800,d,a,b);
                write(i.dst,d);break;
            }
            unsigned op=spec.unary==math_sqrt?0x1e61c000:spec.unary==math_fabs?0x1e60c000:
                        roundingInstruction(i.immediate);
            if(op) {
                int d=home(i.dst);
                reg(op,d,fp(i.a));
                write(i.dst,d);break;
            }
            fmov(0,fp(i.a));if(spec.binary)fmov(1,fp(i.b,1));
            imm(16,spec.unary?(uintptr_t)spec.unary:spec.binary?(uintptr_t)spec.binary:(uintptr_t)spec.predicate);
            word(0xd63f0200); // blr x16
            if(spec.predicate)word(0x12001c00); // and w0,w0,#255
            write(i.dst,0);break;
        }
        case Op::Neg: {
            int d=home(i.dst);
            if(i.type==Type::F64)reg(0x1e614000,d,fp(i.a));
            else reg(0xcb0003e0,d,0,read(i.a));
            write(i.dst,d);break;
        }
        case Op::Eq:case Op::Ne:case Op::Lt:case Op::Le:case Op::Gt:case Op::Ge:compare(i,fused);break;
        case Op::Bounds: {
            int a=read(i.a);
            if(i.b>=0)reg(0xeb00001f,0,a,read(i.b,2));
            else if(i.immediate<4096)reg(0xf100001f|(i.immediate<<10),0,a);
            else {imm(2,i.immediate);reg(0xeb00001f,0,a,2);}
            fail(HS,BoundsError,i);break;
        }
        case Op::JumpFalse:case Op::Require:
            if(i.type==Type::I64) {
                int a=read(i.a);
                if(i.b>=0 && p.loc[i.b].bits) {
                    uint64_t lower=p.loc[i.b].bits;
                    if(lower<4096) reg(0xd1000000|(lower<<10),1,a);
                    else if(0-lower<4096) reg(0x91000000|((0-lower)<<10),1,a);
                    else reg(0xcb000000,1,a,read(i.b,2));
                    a=1;
                }
                if(i.immediate<4096)reg(0xf100001f|(i.immediate<<10),0,a);
                else {imm(2,i.immediate);reg(0xeb00001f,0,a,2);}
                condition=LO;
            } else if(!fused) {reg(0xf100001f,0,read(i.a));condition=NE;}
            if(i.op==Op::Require)fail(condition^1,RequirementError,i);
            else branches.push_back({jump(condition^1),(size_t)i.immediate});
            break;
        case Op::Tick:
            reg(0xf1000400,fuel,fuel);fail(LO,BudgetError,i);
            if(p.f.needs_cancel) {
                memory(false,false,1,call,offsetof(Call,cancel));reg(0xf100001f,0,1);
                size_t done=jump(EQ);
                memory(false,false,1,1,0);reg(0xf100001f,0,1);
                fail(NE,CancelledError,i);patch(done,words.size());
            }
            break;
        case Op::Jump:branches.push_back({jump(),(size_t)i.immediate});break;
        case Op::Return:
            if(i.type!=Type::Void)memory(true,i.type==Type::F64,i.type==Type::F64?fp(i.a):read(i.a),call,offsetof(Call,result));
            epilogue(Success);break;
        }
    }
};
}

std::vector<unsigned char> emit(Plan &p) {
    Plan::Writebacks writebacks;
    p.allocate(20,30,volatileGP,22,&writebacks);
    auto pending=writebacks.begin();
    Emitter e(p);
    e.selectUpdates(writebacks);
    e.prologue();
    std::vector<size_t> labels;
    for(size_t pc=0;pc<p.f.code.size();++pc) {
        labels.push_back(e.words.size());
        // Branches to this label must flush even if the instruction is dead.
        while(pending!=writebacks.end() && pending->first==pc) {
            e.scanStore(pending->second.store,pending->second.offset);
            ++pending;
        }
        if(p.f.code[pc].op==Op::Store) {
            size_t last=e.storeGroup(pc);
            if(last!=pc) {
                labels.resize(last+1,e.words.size());
                pc=last;
                continue;
            }
        }
        emitInstruction(e,p,pc);
    }
    labels.push_back(e.words.size());
    e.epilogue(RequirementError);
    for(auto &fix:e.branches)e.patch(fix.offset,labels.at(fix.target));
    for(auto &err:e.failures) {
        e.patch(err.offset,e.words.size());
        if(err.status==BudgetError)e.imm(e.fuel,0);
        e.imm(1,(uint64_t(err.function)<<32)|uint32_t(err.line));
        e.memory(true,false,1,e.call,offsetof(Call,error_line));
        e.epilogue(err.status);
    }
    if(!e.literals.empty()) {
        if(e.words.size()%2)e.word(0);
        std::map<uint64_t,size_t> pool;
        for(auto &lit:e.literals) {
            auto entry=pool.emplace(lit.second,e.words.size());
            if(entry.second) {e.word(lit.second);e.word(lit.second>>32);}
            e.patch(lit.first,entry.first->second);
        }
    }
    if(e.words.size()>1024*1024/4)throw std::runtime_error("kernel code size limit exceeded");
    std::vector<unsigned char> bytes(e.words.size()*4);
    memcpy(bytes.data(),e.words.data(),bytes.size());
    return bytes;
}
}} // namespace sqkernel::native
