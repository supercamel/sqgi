#pragma once
#include "kernel.h"
#include <bitset>
#include <map>

namespace sqkernel { namespace native {
// Virtual slots are independent of physical frame size. Local arrays always
// keep their contiguous storage, even when their addresses are in registers.
constexpr int MaxSlots = 2048;
using Slots = std::bitset<MaxSlots>;
struct Location {
    int reg = -1, stack = -1;
    bool constant = false;
    uint64_t bits = 0;
};
// Unsigned quotient for 0 <= x <= INT64_MAX and 1 <= d <= INT32_MAX.
// For non-powers of two, round 2^(64+shift)/d up. The error after
// multiplication and shifting is < 1/d, so floor(x/d) is exact.
struct Reciprocal {
    unsigned shift=0;
    uint64_t multiplier=0;
    explicit Reciprocal(unsigned d) {
        while((2u<<shift)<=d) ++shift;
        if(d==(1u<<shift)) return;
        // Divide in two halves so the compiler need not support int128.
        uint64_t high=uint64_t(1)<<(32+shift);
        multiplier=((high/d)<<32)+((high%d)<<32)/d+1;
    }
};
struct Plan {
    Function f;
    std::vector<Location> loc;
    std::vector<bool> skip, fused, fastDivide;
    struct Loop {
        size_t head,body,end,fill;
        int index,limit;
        bool liveIndex,unroll;
        int pointer,stride,stream;
    };
    std::vector<Loop> loops;
    struct Stream {
        struct Step { Op op; int scalar; bool scalarFirst; };
        int src,dst;
        std::vector<Step> steps;
    };
    std::vector<Stream> streams;
    // Each span starts at the current induction variable plus an optional
    // invariant offset. A missing source denotes an invariant fill.
    struct Span { int base,length,offset; };
    struct Transfer {
        Span dst,src;
        int index,limit,value;
        size_t exit;
        bool liveIndex;
    };
    std::map<size_t,Transfer> transfers;
    struct Select {size_t yes,no;};
    std::vector<Select> selections;
    std::vector<int> displacement,scanOffset;
    Slots arguments,singleUse;
    bool ticks = false, calls = false;
    int frameSlots = 0, outgoing = 0;
    struct Callee {
        uintptr_t entry;
        bool ticks,cancel;
        std::bitset<2*MaxParameters> arguments;
    };
    std::vector<Callee> callees;
    unsigned gpCount = 0, fpCount = 0;

    explicit Plan(Function function);
    void foldAddresses();
    // Place volatile registers first in each bank. Values live across
    // helper calls need a saved register or a spill slot.
    struct DelayedStore { Instruction store; int offset; };
    using Writebacks = std::multimap<size_t,DelayedStore>;
    void allocate(unsigned gp, unsigned fp, unsigned volatileGP, unsigned volatileFP,
                  Writebacks *writebacks=nullptr);
    bool floating(int slot) const { return f.slot_types[slot] == Type::F64; }
    bool constant(int slot) const { return slot >= 0 && loc[slot].constant; }
    int divisionShift(int slot) const {
        if(!constant(slot)) return -1;
        uint64_t d=loc[slot].bits;
        if(!d || d>INT64_MAX || (d&(d-1))) return -1;
        int shift=0;
        while(d>1) {d>>=1; ++shift;}
        return shift;
    }
    bool target(size_t pc) const { return targets[pc]; }
private:
    Slots storage;
    std::vector<bool> targets;
    void threadBranches();
    void simplify();
    void specializeCycles();
    void promoteLocals();
    void proveBounds();
    void selectValues();
    void recordWalk(Loop &loop,const Slots &in,const Slots &out,const std::vector<int> &defs);
    void cacheFields(const Loop &loop,unsigned volatileFP,const std::vector<Slots> &live,
                     const std::vector<int> &defs,Writebacks &writebacks);
    void countedLoops(const std::vector<Slots> &live,const std::vector<int> &defs);
    bool transferLoop(size_t head,size_t branch,size_t end,int index,int limit,
                      const std::vector<Slots> &live,const std::vector<int> &defs);
    bool foldAlternatives(const std::vector<Slots> &live);
    bool hoist(const std::vector<Slots> &live);
};
// The body can include forward branches. Resolve them within each copy,
// so an early exit from a conditional cannot skip another iteration.
template<class Emitter> void unrollBody(Emitter &e,Plan &p,const Plan::Loop &loop) {
    if(loop.stride) {
        e.startScan(loop.pointer);
        e.alignScan();
    }
    const size_t start=e.offset();
    std::vector<size_t> labels(loop.end-loop.body);
    for(unsigned copy=0;copy<4;++copy) {
        size_t fixups=e.branches.size();
        for(size_t pc=loop.body;pc<loop.end;++pc) {
            labels[pc-loop.body]=e.offset();
            if(p.skip[pc]) continue;
            if(loop.stride) {
                const auto &i=p.f.code[pc];
                if(pc>=loop.end-2) continue;
                if(p.scanOffset[pc]>=0) {
                    int off=p.scanOffset[pc]+loop.stride*copy;
                    if(i.op==Op::Store) e.scanStore(i,off);
                    else e.scanLoad(i.dst,off);
                    continue;
                }
                if(i.op==Op::Copy && i.a==loop.index) {
                    e.copyIndex(i.dst,loop.index,copy);
                    continue;
                }
            }
            auto choice=p.selections[pc];
            if(choice.yes) e.select(p.f.code[choice.yes],p.f.code[choice.no]);
            else e.instruction(p.f.code[pc],p.fused[pc]);
        }
        while(e.branches.size()>fixups) {
            auto fix=e.branches.back();
            e.patch(fix.offset,labels.at(fix.target-loop.body));
            e.branches.pop_back();
        }
    }
    if(loop.stride) e.advanceScan(loop.index,4*loop.stride);
    e.repeat(loop,start);
}

// Duplicate a short, straight-line loop test at the latch. The first
// test still handles empty loops, and every test consumes exactly one tick.
template<class Emitter> void emitInstruction(Emitter &e,Plan &p,size_t pc) {
    if(p.skip[pc]) return;
    const auto &i=p.f.code[pc];
    if(i.op==Op::Tick && !p.transfers.empty()) {
        auto it=p.transfers.find(pc);
        if(it!=p.transfers.end()) e.transfer(it->second);
    }
    auto loop=p.loops[pc];
    if(loop.body) {
        if(pc==loop.head) {
            if(loop.fill || loop.unroll) {
                int charge=(int)p.loc[loop.limit].bits+1;
                size_t slow=e.reserveFuel(charge);
                if(loop.fill) e.fill(loop);
                else unrollBody(e,p,loop);
                e.branches.push_back({e.jump(),loop.end+1});
                e.patch(slow,e.offset());
                e.restoreFuel(charge);
            }
            e.beginLoop(loop);
            if(loop.stream>=0) e.vectorPrefix(loop,p.streams[loop.stream]);
            if(loop.stride) e.startScan(loop.pointer);
        }
        else {
            if(loop.stride) e.bumpScan(loop.stride);
            e.endLoop(loop);
        }
        return;
    }
    if(p.scanOffset[pc]>=0) {
        if(i.op==Op::Store) e.scanStore(i,p.scanOffset[pc]);
        else e.scanLoad(i.dst,p.scanOffset[pc]);
        return;
    }
    auto choice=p.selections[pc];
    if(choice.yes) {
        e.select(p.f.code[choice.yes],p.f.code[choice.no]);
        return;
    }
    if(i.op==Op::Jump && i.immediate<pc && p.f.code[i.immediate].op==Op::Tick) {
        size_t j=i.immediate+1;
        int count=0;
        for(;j<pc && count<4;++j) {
            if(p.skip[j]) continue;
            auto op=p.f.code[j].op;
            if(op==Op::JumpFalse && p.fused[j] && p.f.code[j].immediate==pc+1) {
                for(size_t k=i.immediate;k<j;++k)
                    if(!p.skip[k]) e.instruction(p.f.code[k],p.fused[k]);
                e.branches.push_back({e.jump(e.condition),j+1});
                return;
            }
            if(op!=Op::Add && op!=Op::Sub && op!=Op::Mul && !(p.fused[j] && op>=Op::Eq && op<=Op::Ge)) break;
            ++count;
        }
    }
    e.instruction(i,p.fused[pc]);
}
// The register allocator and the emitter must agree about which builtins
// invoke a library routine. Zero selects the ordinary libm call.
unsigned roundingInstruction(size_t builtin);
std::vector<unsigned char> emit(Plan &plan);
}} // namespace sqkernel::native
