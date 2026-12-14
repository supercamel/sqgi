#include "workloads.h"
#include <cmath>
#include <iostream>
using namespace sqkernel;
using kernel_workloads::integer;
// Exercise the same source on every backend. Verify the exact exit point,
// including the final failed condition test and effects before a trap.
static unsigned check_control_flow() {
    auto module=compile(R"(
        export i64 prefix(inout i64 data[8], i64 n, i64 cutoff) {
            require(n <= 8);
            i64 total=0;
            for(i64 i=0; i<n; i+=1) {
                total+=data[i];
                if(total>=cutoff) {data[i]=123;} else {data[i]=0;}
            }
            return total;
        }
        export i64 changing(inout i64 data[8], i64 n, i64 delta) {
            require(n>=0 && n<=8);
            for(i64 i=0; i<n; i+=1) {
                data[i]+=i;
                if(i==1) {n+=delta;}
            }
            return n;
        }
        export i64 check_index(inout i64 data[8], i64 n, i64 x) {
            require(n>=0 && n<=8);
            for(i64 i=0; i<n; i+=1) {
                data[i]=i;
                if(x>=0 && x<8 && data[x]!=0) {data[i]+=data[x];}
                if(i==2) {x+=1;}
                data[x]+=1;
            }
            return x;
        }
        export i64 nested(inout i64 data[8], i64 n, i64 x) {
            require(n>=0 && n<=8);
            for(i64 row=0;row<n;row+=1) {
                for(i64 col=0;col<8;col+=1) {data[col]+=row+x;}
            }
            return data[7];
        }
        export async i64 interrupted(inout i64 data[8], i64 n, i64 x) {
            require(n>=0 && n<=8);
            for(i64 i=0;i<n;i+=1) {data[i]=x;}
            return n;
        }
        export i64 checked(inout i64 data[8], i64 n, i64 x) {
            require(n>=0 && n<=8);
            for(i64 i=0;i<n;i+=1) {
                data[i]=x;
                require(x>=0 && x<8 && data[x]>=0);
                i64 unused=n/(x-i);
            }
            return x;
        }
    )","control-flow.sqk");
    unsigned cases=0;
    for(size_t fn=0;fn<module->functions.size();++fn) {
        auto &function=module->functions[fn];
        auto prepared=prepare(*module,fn);
        for(int n:{-1,0,1,3,7,8,9}) for(int64_t x:{int64_t(-1),int64_t(0),int64_t(2),int64_t(7),
                                                  int64_t(8),int64_t(INT64_MIN),int64_t(INT64_MAX)})
        for(uint64_t fuel:{uint64_t(0),uint64_t(1),uint64_t(2),uint64_t(7),uint64_t(8),uint64_t(9),
                           uint64_t(10),uint64_t(72),uint64_t(73),uint64_t(UINT64_MAX)}) {
            std::vector<uint64_t> data={1234,1,2,3,4,5,6,7,8,5678},expected=data;
            uint64_t args[]={(uintptr_t)(data.data()+1),(uint64_t)n,(uint64_t)x};
            uint64_t ref[]={(uintptr_t)(expected.data()+1),(uint64_t)n,(uint64_t)x};
            uint64_t cancel=function.is_async && x==2;
            Call a{args,0,fuel,0,0,&cancel},b{ref,0,fuel,0,0,&cancel};
            auto status=execute(prepared,a),want=interpret(*module,fn,b);
            if(status!=want || a.result!=b.result || a.fuel!=b.fuel || a.error_line!=b.error_line ||
               a.error_function!=b.error_function || data!=expected || data.front()!=1234 || data.back()!=5678)
                throw std::runtime_error(function.name+" control flow mismatch n="+std::to_string(n)+
                                         " x="+std::to_string(x)+" fuel="+std::to_string(fuel));
            ++cases;
        }
    }
    return cases;
}

// The optimized fill must consume its final condition tick. A short
// budget permits only the prefix, even when the store value is invariant.
static unsigned check_fills() {
    unsigned cases=0;
    for(int count:{1,2,5,17,63,64,65}) {
        std::string n=std::to_string(count);
        auto module=compile(
            "export i64 fill(inout i64 a[65],i64 v) { i64 i=0; for(i=0;i<"+n+";i+=1) {a[i]=v;} return i; }"
            "export void floating(inout f64 a[65],f64 v) { for(i64 i=0;i<"+n+";i+=1) {a[i]=v;} }"
            "export void growing(inout i64 a[65],i64 v) { for(i64 i=0;i<"+n+";i+=1) {a[i]=i;} }"
            "export void clear(inout i64 a[65],i64 v) { for(i64 i=0;i<"+n+";i+=1) {a[i]=0;} }",
            "array-fill.sqk");
        for(size_t fn=0;fn<4;++fn) for(int budget=0;budget<=count+2;++budget) {
            const uint64_t value=kernel_workloads::bits(-3.125);
            std::vector<uint64_t> data(67,0xdeadbeef),expected=data;
            uint64_t args[]={(uintptr_t)(data.data()+1),value};
            uint64_t refs[]={(uintptr_t)(expected.data()+1),value};
            Call a{args,0,(uint64_t)budget,0},b{refs,0,(uint64_t)budget,0};
            auto actual=execute(*module,fn,a),want=interpret(*module,fn,b);
            if(actual!=want || a.result!=b.result || a.fuel!=b.fuel || a.error_line!=b.error_line ||
               a.error_function!=b.error_function || data!=expected || data.front()!=0xdeadbeef ||
               data.back()!=0xdeadbeef || actual!=(budget>count?Success:BudgetError))
                throw std::runtime_error("array fill mismatch n="+n+" budget="+std::to_string(budget));
            ++cases;
        }
    }
    return cases;
}

// Compare against a forward cell-by-cell loop, including when a store
// changes a future input. Cover partial batches and the last condition tick.
static unsigned check_array_copies() {
    auto m=compile(R"(
        export i64 cells(in i64 src[41], inout i64 dst[41], i64 n) {
            require(n>=0 && n<=41);
            i64 i=0;
            for(i=0;i<n;i+=1) {dst[i]=src[i];}
            return i;
        }
        export i64 reals(in f64 src[41], inout f64 dst[41], i64 n) {
            require(n>=0 && n<=41);
            i64 i=0;
            for(i=0;i<n;i+=1) {dst[i]=src[i];}
            return i;
        }
        export i64 last(in i64 src[41], inout i64 dst[41], i64 n) {
            require(n>=0 && n<=41);
            i64 value=-1;
            for(i64 i=0;i<n;i+=1) {value=src[i];dst[i]=value;}
            return value;
        }
        export i64 shifted(in i64 src[41], inout i64 dst[41], i64 n) {
            require(n>=0 && n<=40);
            for(i64 i=0;i<n;i+=1) {dst[i]=src[i+1];}
            return n;
        }
        export i64 scale(in f64 src[41], inout f64 dst[41], i64 n, f64 a) {
            require(n>=0 && n<=41);
            for(i64 i=0;i<n;i+=1) {dst[i]=src[i]*a-1.0;}
            return n;
        }
        export i64 reverse(in f64 src[41], inout f64 dst[41], i64 n, f64 a) {
            require(n>=0 && n<=41);
            for(i64 i=0;i<n;i+=1) {dst[i]=a/(2.0-src[i]);}
            return n;
        }
        export i64 chain(in f64 src[41], inout f64 dst[41], i64 n, f64 a) {
            require(n>=0 && n<=41);
            for(i64 i=0;i<n;i+=1) {dst[i]=(a*src[i]+0.125)/a-0.5;}
            return n;
        }
        export i64 changing(in f64 src[41], inout f64 dst[41], i64 n, f64 a) {
            require(n>=0 && n<=41);
            for(i64 i=0;i<n;i+=1) {dst[i]=src[i]+a;a+=0.25;}
            return n;
        }
    )","copy.sqk");
    using kernel_workloads::bits;
    using kernel_workloads::real;
    unsigned cases=0;
    for(size_t fn=0;fn<m->functions.size();++fn) for(int delta:{-42,-7,-1,0,1,2,3,4,5,7,8,42})
    for(uint64_t n:{0,1,7,8,9,15,16,17,31,32,40,41}) {
        if(fn==3 && n==41) continue;
        for(uint64_t budget=0;budget<=n+2;++budget) {
            std::vector<uint64_t> data(129);
            for(size_t j=0;j<data.size();++j) data[j]=j*0x9e3779b97f4a7c15ULL;
            double factor=1.0+std::ldexp(1.0,-27);
            data[43]=bits(1.0-std::ldexp(1.0,-27)); // product rounds to one before subtraction
            data[44]=bits(-0.0);
            data[45]=0x7ff8000000012345ULL;
            data[46]=bits(2.0);
            data[47]=bits(-INFINITY);
            data[48]=1; // smallest positive subnormal
            auto ref=data,model=data;
            uint64_t result=fn==2?UINT64_MAX:n;
            double scalar=factor;
            for(uint64_t i=0;i<std::min(n,budget);++i) {
                uint64_t value=model[43+i+(fn==3)];
                if(fn==4 || fn==6) {
                    volatile double product=real(value)*scalar;
                    value=bits(fn==4?product-1.0:(product+0.125)/scalar-0.5);
                }
                if(fn==5) value=bits(scalar/(2.0-real(value)));
                if(fn==7) {value=bits(real(value)+scalar);scalar+=0.25;}
                model[43+delta+i]=value;
                if(fn==2) result=value;
            }
            uint64_t args[]={(uintptr_t)(data.data()+43),(uintptr_t)(data.data()+43+delta),n,bits(factor)};
            uint64_t refs[]={(uintptr_t)(ref.data()+43),(uintptr_t)(ref.data()+43+delta),n,bits(factor)};
            Call a{args,123,budget,0},b{refs,123,budget,0};
            auto status=execute(*m,fn,a),want=interpret(*m,fn,b);
            if(status!=want || status!=(budget>n?Success:BudgetError) ||
               a.result!=b.result || a.result!=(budget>n?result:123) ||
               a.fuel!=b.fuel || a.fuel!=(budget>n?budget-n-1:0) ||
               a.error_line!=b.error_line || a.error_function!=b.error_function ||
               data!=model || data!=ref)
                throw std::runtime_error("array copy mismatch "+m->functions[fn].name+" n="+std::to_string(n)+
                                         " offset="+std::to_string(delta)+" budget="+std::to_string(budget));
            ++cases;
        }
    }
    return cases;
}

// Borrowed views may overlap in either direction. Compute the expected
// prefix in scalar order, including the order of ticks and bounds errors.
static unsigned check_dynamic_transfers() {
    auto m=compile(R"(
        export i64 transfer(inout i64 dst[], in i64 src[], i64 first, i64 end,
                            i64 to, i64 from, i64 value) {
            i64 i=first;
            for(i=first;i<end;i+=1) {
                dst[to+i]=src[i+from];
            }
            return i;
        }
        export i64 prefix(inout i64 dst[], in i64 src[], i64 first, i64 end,
                          i64 to, i64 from, i64 value) {
            for(i64 i=0;i<dst.len();i+=1) {dst[i]=src[i];}
            return dst.len();
        }
        export i64 fill(inout f64 dst[], in f64 src[], i64 first, i64 end,
                        i64 to, i64 from, f64 value) {
            i64 i=first;
            for(i=first;i<end;i+=1) {dst[i+to]=value;}
            return i;
        }
        export i64 clear_range(inout i64 dst[], in i64 src[], i64 first, i64 end,
                               i64 to, i64 from, i64 value) {
            for(i64 i=first;i<end;i+=1) {dst[i]=-1;}
            return end;
        }
    )","dynamic-transfer.sqk");
    unsigned cases=0;
    for(size_t fn=0;fn<4;++fn) for(int delta:{-43,-1,0,1,2,3,4,7,8,43})
    for(uint64_t n=0;n<=33;++n) for(int variant=0;variant<6;++variant) {
        const uint64_t srcLen=variant==1 && n?n-1:40;
        const uint64_t dstLen=fn==1?n:variant==2 && n?n-1:40;
        const uint64_t first=fn==1?0:variant==3?UINT64_MAX:variant==4?uint64_t(INT64_MIN):3;
        const uint64_t end=variant==5 && fn!=1?1:first+n;
        const uint64_t to=variant==2 || variant==4?0-first:variant==3?1:0;
        const uint64_t from=0-first;
        const uint64_t value=n%2?0x7ff8000000001234ULL:0x8000000000000000ULL;
        for(uint64_t budget:{uint64_t(0),n/2,n,n+1,UINT64_MAX}) {
            std::vector<uint64_t> data(144);
            for(size_t j=0;j<data.size();++j) data[j]=j*0x9e3779b97f4a7c15ULL;
            auto ref=data,model=data;
            uint64_t left=budget,i=first;
            Status expected=Success;
            for(;;++i) {
                if(!left) {expected=BudgetError;break;}
                --left;
                if(integer(i)>=integer(end)) break;
                uint64_t d=i+(fn==0 || fn==2?to:0),s=i+(fn==0?from:0);
                if(d>=dstLen || (fn<2 && s>=srcLen)) {expected=BoundsError;break;}
                model[48+delta+d]=fn<2?model[48+s]:fn==2?value:UINT64_MAX;
            }
            uint64_t args[]={(uintptr_t)(data.data()+48+delta),(uintptr_t)(data.data()+48),
                             first,end,to,from,value,dstLen,srcLen};
            uint64_t refs[]={(uintptr_t)(ref.data()+48+delta),(uintptr_t)(ref.data()+48),
                             first,end,to,from,value,dstLen,srcLen};
            Call a{args,123,budget,0},b{refs,123,budget,0};
            auto status=execute(*m,fn,a),oracle=interpret(*m,fn,b);
            if(status!=expected || status!=oracle || a.fuel!=left || a.fuel!=b.fuel ||
               a.result!=b.result || a.result!=(expected==Success?(fn==3?end:i):123) ||
               a.error_line!=b.error_line || a.error_function!=b.error_function ||
               data!=model || data!=ref)
                throw std::runtime_error("dynamic transfer "+m->functions[fn].name+
                    " n="+std::to_string(n)+" variant="+std::to_string(variant)+
                    " budget="+std::to_string(budget)+" offset="+std::to_string(delta));
            ++cases;
        }
    }
    return cases;
}

// The untaken add must leave even a negative zero or signaling NaN intact.
// Also exercise a conditional update in a loop with a partial fuel budget.
static unsigned check_conditional_add() {
    using kernel_workloads::bits;
    using kernel_workloads::real;
    auto m=compile(R"(
        export f64 update(f64 x, f64 delta, f64 gate) {
            if(gate>0.0) {x+=delta;}
            return x;
        }
        export f64 accumulate(f64 x, f64 delta, in i64 mask[16]) {
            for(i64 i=0;i<16;i+=1) {
                if(mask[i]!=0) {x+=delta;}
                delta+=delta;
            }
            return x;
        }
    )","conditional-add.sqk");
    unsigned cases=0;
    const uint64_t snan=0x7ff0000000000123ULL;
    for(uint64_t x:{bits(-0.),bits(1.5),snan}) for(uint64_t delta:{bits(0.),bits(-2.),snan})
        for(uint64_t gate:{bits(-1.),bits(0.),bits(1.),bits(NAN)}) {
            bool take=real(gate)>0;
            if(take && (x==snan || delta==snan)) continue;
            uint64_t args[]={x,delta,gate};
            Call a{args,123,10,0},b=a;
            uint64_t expected=take?bits(real(x)+real(delta)):x;
            if(execute(*m,0,a)!=Success || interpret(*m,0,b)!=Success ||
               a.result!=expected || b.result!=expected || a.fuel!=10 || a.fuel!=b.fuel)
                throw std::runtime_error("conditional add mismatch");
            ++cases;
        }
    for(unsigned pattern:{0u,65535u,0x5a83u,0xaaaau}) for(uint64_t budget=0;budget<=18;++budget) {
        uint64_t mask[16];
        double x=-0.,delta=-0.25;
        uint64_t args[]={bits(x),bits(delta),(uintptr_t)mask};
        for(int i=0;i<16;++i) {
            mask[i]=(pattern>>i)&1;
            if(mask[i]) x+=delta;
            delta+=delta;
        }
        Call a{args,123,budget,0},b=a;
        auto status=execute(*m,1,a),want=interpret(*m,1,b);
        if(status!=want || status!=(budget>16?Success:BudgetError) || a.result!=b.result ||
           a.result!=(budget>16?bits(x):123) || a.fuel!=b.fuel || a.fuel!=(budget>16?budget-17:0) ||
           a.error_line!=b.error_line || a.error_function!=b.error_function)
            throw std::runtime_error("conditional accumulation mismatch");
        ++cases;
    }
    return cases;
}

// The same constants feed both copies and conditional stores. Preserve
// full-width values, partial effects on failure and both branch directions.
static unsigned check_loop_choices() {
    auto m=compile(R"(
        export i64 choose(in i64 src[19], inout i64 dst[19], i64 pivot) {
            i64 value=0;
            for(i64 i=0;i<19;i+=1) {
                if(src[i]<pivot) {value=-4294967297;} else {value=4294967297;}
                if(src[i]==pivot) {dst[i]=-4294967297;} else {dst[i]=4294967297;}
                dst[i]+=value;
            }
            return value;
        }
    )","choices.sqk");
    unsigned cases=0;
    for(int pivot:{-4,-1,0,2,4}) for(uint64_t budget=0;budget<=21;++budget) {
        std::vector<uint64_t> input(19),out(19,7),ref=out,model=out;
        int64_t value=0;
        for(int i=0;i<19;++i) {
            int x=i%7-3;
            input[i]=x;
            if((unsigned)i>=budget) continue;
            value=x<pivot?-4294967297LL:4294967297LL;
            model[i]=(x==pivot?-4294967297LL:4294967297LL)+value;
        }
        uint64_t args[]={(uintptr_t)input.data(),(uintptr_t)out.data(),(uint64_t)pivot};
        uint64_t refs[]={args[0],(uintptr_t)ref.data(),args[2]};
        Call a{args,123,budget,0},b{refs,123,budget,0};
        auto status=execute(*m,0,a),want=interpret(*m,0,b);
        if(status!=want || status!=(budget>19?Success:BudgetError) || out!=model || out!=ref ||
           a.result!=b.result || a.result!=(budget>19?(uint64_t)value:123) || a.fuel!=b.fuel ||
           a.error_line!=b.error_line || a.error_function!=b.error_function)
            throw std::runtime_error("loop choice mismatch");
        ++cases;
    }
    return cases;
}

// A merged guard must preserve signed endpoints, even when the unsigned
// distance from the lower bound wraps or does not fit an immediate.
static unsigned check_ranges_and_choices() {
    auto m=compile(R"(
        export i64 signed_range(i64 x) { require(x>=-255 && x<=255); return x; }
        export i64 positive(i64 x) { require(x>=5 && x<17); return x; }
        export i64 negative(i64 x) { require(x>=-17 && x<-5); return x; }
        export i64 high(i64 x) { require(x>=9223372036854775800 && x<=9223372036854775807); return x; }
        export i64 low(i64 x) { require(x>=-9223372036854775807 && x<=-9223372036854775800); return x; }
        export i64 wide(i64 x) { require(x>=-4294967296 && x<=4294967296); return x; }
        export i64 empty(i64 x) { require(x>=5 && x<5); return x; }
        export i64 reversed(i64 x) { require(x>=5 && x<=-5); return x; }
        export i64 lines(i64 x) {
            require(x>=-5);
            require(x<=5);
            return x;
        }
        export i64 choose(i64 x) {
            i64 a=x+1;
            i64 b=x-1;
            if(x<0) { a=x; } else { a=b; }
            if(x>0) { b=a; } else { b=x; }
            return a+b;
        }
    )","ranges.sqk");
    const int64_t endpoints[][2]={{-255,255},{5,16},{-17,-6},{INT64_MAX-7,INT64_MAX},
        {INT64_MIN+1,INT64_MIN+8},{-4294967296LL,4294967296LL},{5,4},{5,-5},{-5,5}};
    unsigned cases=0;
    for(auto &pair:endpoints) for(int64_t endpoint:pair) for(int delta=-1;delta<=1;++delta) {
        uint64_t arg=(uint64_t)endpoint+delta;
        int64_t x=integer(arg);
        for(size_t fn=0;fn<m->functions.size();++fn) {
            bool choice=fn==9;
            bool valid=choice || (x>=endpoints[fn][0] && x<=endpoints[fn][1]);
            uint64_t expect=choice?(x<0?arg:arg-1)+(x>0?arg-1:arg):arg;
            Call a{&arg,123,11,0},b=a;
            auto status=execute(*m,fn,a);
            if(status!=interpret(*m,fn,b) || status!=(valid?Success:RequirementError) ||
               a.result!=b.result || a.result!=(valid?expect:123) || a.fuel!=11 ||
               a.error_line!=b.error_line || a.error_function!=b.error_function)
                throw std::runtime_error("range or choice "+m->functions[fn].name+" x="+std::to_string(x));
            ++cases;
        }
    }
    return cases;
}

static unsigned check_branch_loops() {
    auto module=compile(R"(
        export i64 counted(inout i64 a[32],i64 x) {
            i64 total=0;
            for(i64 j=0;j<32;j+=1) {
                if(a[j]<x) {total+=a[j];}
                a[j]=total;
            }
            return total;
        }
        export i64 range(inout i64 a[32],i64 x) {
            a[0]=x;
            require(a[0]==6 || a[0]==5);
            a[1]=x;
            require(x==5 || x==6);
            return x;
        }
        export i64 distinct(inout i64 a[32],i64 x) {
            require(x==3 || x==5);
            require(x==3 || a[x]==5);
            return x;
        }
        export i64 shorted(inout i64 a[32],i64 x) {
            require(x==-1 || a[x]==1);
            return x;
        }
    )","branches.sqk");
    unsigned cases=0;
    for(size_t fn=0;fn<4;++fn) for(int x:{-1,0,1,3,4,5,6,7,33})
    for(uint64_t budget=0;budget<=34;++budget) {
        std::vector<uint64_t> data(32);
        for(size_t j=0;j<data.size();++j) data[j]=j%9;
        auto expected=data;
        uint64_t args[]={(uintptr_t)data.data(),(uint64_t)x};
        uint64_t refs[]={(uintptr_t)expected.data(),(uint64_t)x};
        Call a{args,123,budget,0},b{refs,123,budget,0};
        auto actual=execute(*module,fn,a),want=interpret(*module,fn,b);
        if(actual!=want || a.result!=b.result || a.fuel!=b.fuel || a.error_line!=b.error_line ||
           a.error_function!=b.error_function || data!=expected)
            throw std::runtime_error("branch/loop mismatch "+module->functions[fn].name);
        ++cases;
    }
    return cases;
}

// Exercise field offsets and each lane of a grouped record scan. Compare
// against the first eligible minimum and the interpreter's exact fuel use.
static unsigned check_record_scans() {
    auto module=compile(R"(
        struct Entry {
            rank: i64
            cost: f64
            active: i64
        }
        export function cheapest(items: Entry[32], limit: f64): i64 {
            local pick = -1
            for (local j = 0; j < 32; j++) {
                if (items[j].active == 1 && items[j].cost < limit) {
                    limit = items[j].cost
                    pick = j
                }
            }
            return pick
        }
        export function first(items: Entry[32], limit: i64): i64 {
            local pick = -1
            for (local j = 0; j < 32; j++) {
                if (items[j].active == 1 && items[j].rank < limit) {
                    limit = items[j].rank
                    pick = j
                }
            }
            return pick
        }
    )","record-scan.sqk");
    unsigned cases=0;
    for(int winner=-1;winner<32;++winner) {
        std::vector<uint64_t> data(32*3);
        for(int j=0;j<32;++j) {
            bool match=winner>=0 && (j==winner || j==winner+1);
            bool active=match || j%3!=0;
            data[3*j]=match?1:active?20:0;
            data[3*j+1]=kernel_workloads::bits(match?-0.25:!active?-INFINITY:j%2?NAN:20.);
            data[3*j+2]=active;
        }
        auto expected=data;
        for(size_t fn=0;fn<2;++fn) for(uint64_t budget=0;budget<=34;++budget) {
            uint64_t args[]={(uintptr_t)data.data(),fn?10:kernel_workloads::bits(10.)};
            uint64_t refs[]={(uintptr_t)expected.data(),args[1]};
            Call a{args,123,budget,0},b{refs,123,budget,0};
            auto actual=execute(*module,fn,a),want=interpret(*module,fn,b);
            if(actual!=want || a.result!=b.result || a.fuel!=b.fuel || a.error_line!=b.error_line ||
               a.error_function!=b.error_function || data!=expected ||
               actual!=(budget>32?Success:BudgetError) || (actual==Success && a.result!=(uint64_t)winner))
                throw std::runtime_error("record scan mismatch "+module->functions[fn].name+
                    " winner="+std::to_string(winner)+" budget="+std::to_string(budget));
            ++cases;
        }
    }
    return cases;
}

// Exercise a strided scan with a second, unit-stride stream. At the raw
// Call boundary the streams can share storage. Later iterations must see
// any earlier writes, including writes immediately before a failed tick.
static unsigned check_record_streams() {
    auto m=compile(R"(
        struct Row {
            lo: i64
            hi: i64
            weight: f64
            tag: i64
            tail: i64
        }
        export function scan(rows: Row[12], inout output: i64[12], n: i64): i64 {
            require(n >= 0 && n <= 12)
            local sum = 0
            for (local i = 0; i < n; i++) {
                if (rows[i].lo < rows[i].hi) {
                    output[i] = rows[i].tag + 7
                    sum++
                } else { output[i] = -17 }
            }
            return sum
        }
        export function init(inout rows: Row[12], inout output: i64[12], n: i64): i64 {
            require(n >= 0 && n <= 12)
            for (local i = 0; i < n; i++) {
                rows[i].lo = -2147483648
                rows[i].hi = 4294967301
                rows[i].weight = -0.0
                rows[i].tag = 0
                rows[i].tail = -1
                output[i] = 0
            }
            return n
        }
        export function partial(inout rows: Row[12], inout output: i64[12], n: i64): i64 {
            require(n >= 0 && n <= 12)
            for (local i = 0; i < n; i++) {
                rows[i].lo = 17
                rows[i].hi = 17
                require(i != 3)
                rows[i].weight = 0.0
                rows[i].tag = -1
            }
            return n
        }
    )","record-streams.sqk");
    unsigned cases=0;
    for(size_t fn=0;fn<3;++fn) for(int n:{0,1,3,4,11,12})
    for(int offset:{0,5,9,60}) for(uint64_t budget=0;budget<=14;++budget) {
        std::vector<uint64_t> data(74,0xdeadbeef);
        for(int i=0;i<12;++i) {
            data[1+5*i]=i%3;
            data[2+5*i]=1;
            data[4+5*i]=i;
        }
        auto ref=data,model=data;
        auto *rows=model.data()+1;
        auto *out=rows+offset;
        uint64_t result=fn?n:0;
        Status status=budget>(unsigned)n?Success:BudgetError;
        for(int i=0;i<n && (unsigned)i<budget;++i) {
            auto *row=rows+i*5;
            if(fn==0) {
                if(integer(row[0])<integer(row[1])) {out[i]=row[3]+7;++result;}
                else out[i]=uint64_t(-17);
            } else if(fn==1) {
                row[0]=uint64_t(INT32_MIN);
                row[1]=4294967301ULL;
                row[2]=kernel_workloads::bits(-0.0);
                row[3]=0;
                row[4]=UINT64_MAX;
                out[i]=0;
            } else {
                row[0]=row[1]=17;
                if(i==3) {status=RequirementError;break;}
                row[2]=0;
                row[3]=UINT64_MAX;
            }
        }
        uint64_t args[]={(uintptr_t)(data.data()+1),(uintptr_t)(data.data()+1+offset),(uint64_t)n};
        uint64_t refs[]={(uintptr_t)(ref.data()+1),(uintptr_t)(ref.data()+1+offset),(uint64_t)n};
        Call a{args,123,budget,0},b{refs,123,budget,0};
        auto actual=execute(*m,fn,a),want=interpret(*m,fn,b);
        if(actual!=want || actual!=status || a.result!=b.result || a.result!=(status==Success?result:123) ||
           a.fuel!=b.fuel || a.error_line!=b.error_line || a.error_function!=b.error_function ||
           data!=model || data!=ref)
            throw std::runtime_error("record streams "+m->functions[fn].name+" n="+std::to_string(n)+
                                     " offset="+std::to_string(offset)+" budget="+std::to_string(budget));
        ++cases;
    }
    return cases;
}

// An update can be kept in a register across conditionals, but a saved
// value must survive a later overwrite. A second stream may alias a field,
// and a failing guard must leave earlier stores visible to the caller.
static unsigned check_field_updates() {
    using kernel_workloads::bits;
    using kernel_workloads::real;
    auto m=compile(R"(
        struct Row {
            x: f64
            y: f64
            saved: f64
            enabled: i64
        }
        export function adjust(inout rows: Row[12], n: i64): i64 {
            require(n >= 0 && n <= 12)
            for (local i = 0; i < n; i++) {
                if (rows[i].enabled != 0) {
                    rows[i].x += 1.0
                    local original = rows[i].x
                    rows[i].y = -rows[i].y
                    if (rows[i].x < 0.0) {
                        rows[i].x = -0.0
                        rows[i].saved = original
                    }
                    if (rows[i].x > 2.0) { rows[i].x = 2.0 }
                    if (rows[i].y < 0.0) { rows[i].y = rows[i].x }
                    rows[i].saved += rows[i].x
                }
            }
            return n
        }
        export function shared(inout rows: Row[12], n: i64, inout other: f64[12]): i64 {
            require(n >= 0 && n <= 12)
            for (local i = 0; i < n; i++) {
                rows[i].x = rows[i].x + 1.0
                other[i] = -other[i]
                if (rows[i].x < 0.0) { rows[i].x = 0.0 }
                rows[i].saved = rows[i].x
            }
            return n
        }
        export function checked(inout rows: Row[12], n: i64): i64 {
            require(n >= 0 && n <= 12)
            for (local i = 0; i < n; i++) {
                rows[i].x = rows[i].x + 1.0
                require(i != 4)
                if (rows[i].x < 0.0) { rows[i].x = 0.0 }
                rows[i].saved = rows[i].x
            }
            return n
        }
    )","field-updates.sqk");
    unsigned cases=0;
    for(size_t fn=0;fn<3;++fn) for(int offset:{0,3,12,48}) {
        if(fn!=1 && offset) continue;
        for(int n:{0,1,4,5,11,12}) for(uint64_t budget=0;budget<=14;++budget) {
            std::vector<uint64_t> data(62,bits(-17.0));
            const double ys[]={-0.0,0.0,-1.0,1.0,NAN,INFINITY};
            for(int i=0;i<12;++i) {
                data[1+4*i]=bits(double(i%6)-2.0);
                data[2+4*i]=bits(ys[i%6]);
                data[4+4*i]=(i%4!=2);
            }
            auto ref=data,model=data;
            Status status=budget>(unsigned)n?Success:BudgetError;
            for(int i=0;i<n && (unsigned)i<budget;++i) {
                auto *row=model.data()+1+4*i;
                if(fn==0 && !row[3]) continue;
                double original=real(row[0])+1.0;
                row[0]=bits(original);
                if(fn==0) row[1]=bits(-real(row[1]));
                if(fn==1) {
                    auto &other=model[1+offset+i];
                    other=bits(-real(other));
                }
                if(fn==2 && i==4) {status=RequirementError;break;}
                if(real(row[0])<0.0) row[0]=bits(fn==0?-0.0:0.0);
                if(fn==0) {
                    if(real(row[0])>2.0) row[0]=bits(2.0);
                    if(real(row[1])<0.0) row[1]=row[0];
                    if(original<0.0) row[2]=bits(original);
                    row[2]=bits(real(row[2])+real(row[0]));
                } else row[2]=row[0];
            }
            uint64_t args[]={(uintptr_t)(data.data()+1),(uint64_t)n,(uintptr_t)(data.data()+1+offset)};
            uint64_t refs[]={(uintptr_t)(ref.data()+1),(uint64_t)n,(uintptr_t)(ref.data()+1+offset)};
            Call a{args,123,budget,0},b{refs,123,budget,0};
            auto actual=execute(*m,fn,a),want=interpret(*m,fn,b);
            if(actual!=status || actual!=want || a.result!=b.result || a.result!=(uint64_t)(status==Success?n:123) ||
               a.fuel!=b.fuel || a.error_line!=b.error_line || a.error_function!=b.error_function ||
               data!=ref || data!=model)
                throw std::runtime_error("field update mismatch "+m->functions[fn].name+" n="+std::to_string(n)+
                                         " offset="+std::to_string(offset)+" budget="+std::to_string(budget));
            ++cases;
        }
    }
    return cases;
}

// Short cyclic indices may expose a whole local array to register
// promotion. Check each possible partial period, including failure between
// two writes. A different initial counter or step must retain its phase.
static unsigned check_cyclic_arrays() {
    unsigned cases=0;
    for(int period:{2,3,4,5}) {
        std::string p=std::to_string(period);
        auto m=compile(
            "export i64 rotate(inout i64 output[16],i64 n,i64 stop) {"
            " i64 a[5]; i64 total=0;"
            " for(i64 i=0;i<n;i+=1) {"
            "   i64 idx=i%"+p+"; i64 next=(idx+1)%"+p+";"
            "   a[idx]+=i+3; output[i]=a[idx];"
            "   require(i!=stop);"
            "   a[next]+=a[idx]; total+=a[(i+1)%"+p+"];"
            " } return total; }"
            "export i64 stride(inout i64 output[16],i64 n,i64 stop) {"
            " i64 a[5]; i64 total=0;"
            " for(i64 i=1;i<n;i+=2) {"
            "   i64 idx=i%"+p+"; a[idx]+=i+3; output[i]=a[idx]; total+=a[idx];"
            " } return total; }","cyclic-array.sqk");
        for(size_t fn=0;fn<2;++fn) for(int n:{-1,0,1,2,3,4,5,7,8,9,13,16,17})
        for(int stop:{-1,0,2,4,11}) for(uint64_t budget=0;budget<=18;++budget) {
            std::vector<uint64_t> data(18,0xdeadbeef),ref=data,model=data;
            uint64_t cells[5]={},total=0,fuel=budget;
            Status status=Success;
            for(int i=fn?1:0;;i+=fn?2:1) {
                if(!fuel) {status=BudgetError;break;}
                --fuel;
                if(i>=n) break;
                int idx=i%period,next=(idx+1)%period;
                cells[idx]+=i+3;
                if(i>=16) {status=BoundsError;break;}
                model[i+1]=cells[idx];
                if(fn) total+=cells[idx];
                else {
                    if(i==stop) {status=RequirementError;break;}
                    cells[next]+=cells[idx];
                    total+=cells[next];
                }
            }
            uint64_t args[]={(uintptr_t)(data.data()+1),(uint64_t)n,(uint64_t)stop};
            uint64_t refs[]={(uintptr_t)(ref.data()+1),args[1],args[2]};
            Call a{args,123,budget,0},b{refs,123,budget,0};
            auto actual=execute(*m,fn,a),want=interpret(*m,fn,b);
            if(actual!=want || actual!=status || a.result!=b.result || a.result!=(status==Success?total:123) ||
               a.fuel!=b.fuel || a.fuel!=fuel || a.error_line!=b.error_line || a.error_function!=b.error_function ||
               data!=model || data!=ref)
                throw std::runtime_error("cyclic array "+m->functions[fn].name+" period="+p+
                                         " n="+std::to_string(n)+" budget="+std::to_string(budget));
            ++cases;
        }
    }
    return cases;
}

static unsigned check_local_cells() {
    auto module=compile(R"(
        function bump(inout a: f64[2], value: f64) {
            a[1] += value
            a[0] += a[1]
        }
        export function accumulate(inout output: f64[8], n: i64, step: f64): f64 {
            local state: f64[2]
            for (local j = 0; j < n; j++) {
                local fresh: f64[2]
                bump(fresh, step)
                bump(state, fresh[0])
                output[j] = state[0]
            }
            return state[0]
        }
        export function indexed(inout output: f64[8], n: i64, step: f64): f64 {
            local scratch: f64[2]
            bump(scratch, step)
            scratch[n] += step
            output[0] = scratch[0]
            return scratch[1]
        }
        export function wrapped(): i64 {
            return (4611686018427387904 * 4 + 7) - 11
        }
    )","local-cells.sqk");
    unsigned cases=0;
    for(size_t fn=1;fn<=2;++fn) for(int n=-1;n<=9;++n)
    for(double step:{-0.0,0.25,-1.5}) for(uint64_t budget=0;budget<=11;++budget) {
        std::vector<uint64_t> data(8,kernel_workloads::bits(-42.)),expected=data;
        uint64_t args[]={(uintptr_t)data.data(),(uint64_t)n,kernel_workloads::bits(step)};
        uint64_t refs[]={(uintptr_t)expected.data(),args[1],args[2]};
        Call a{args,123,budget,0},b{refs,123,budget,0};
        auto actual=execute(*module,fn,a),want=interpret(*module,fn,b);
        if(actual!=want || a.result!=b.result || a.fuel!=b.fuel || a.error_line!=b.error_line ||
           a.error_function!=b.error_function || data!=expected)
            throw std::runtime_error("local cell mismatch "+module->functions[fn].name);
        if(fn==1 && actual==Success) {
            double total=0,velocity=0;
            for(int j=0;j<n;++j) {
                velocity+=step;
                total+=velocity;
                if(data[j]!=kernel_workloads::bits(total)) throw std::runtime_error("local cell reset");
            }
            if(a.result!=kernel_workloads::bits(total)) throw std::runtime_error("local cell result");
        }
        ++cases;
    }
    Call call{nullptr,0,1,0};
    if(execute(*module,3,call)!=Success || integer(call.result)!=-4)
        throw std::runtime_error("constant expression did not wrap");
    return cases+1;
}

// The fast and short-budget paths must update the same fields in order,
// including the last complete record before an exhausted tick.
static unsigned check_record_updates() {
    auto m=compile(R"(
        struct Sample {
            value: f64
            delta: f64
            enabled: i64
        }
        export function update(inout items: Sample[32], n: i64) {
            require(n >= 0 && n <= 32)
            for (local j = 0; j < n; j++) {
                if (items[j].enabled != 0) {
                    items[j].value += items[j].delta
                    if (items[j].value < 0.0) { items[j].delta = -items[j].delta }
                    items[j].enabled = 0
                }
            }
        }
        export function all(inout items: Sample[32], n: i64) {
            for (local j = 0; j < 32; j++) {
                items[j].value += items[j].delta
                items[j].enabled = 0
            }
        }
    )","record-updates.sqk");
    unsigned cases=0;
    for(int n:{-1,0,1,3,4,7,19,31,32,33}) for(size_t fn=0;fn<2;++fn) {
        if(fn && n!=32) continue;
        for(uint64_t budget=0;budget<=34;++budget) {
            std::vector<uint64_t> data(98,0xdeadbeef),model=data;
            for(int j=0;j<32;++j) {
                double value=j-12.0,delta=j%2?0.25:-0.5;
                bool enabled=j%3!=0;
                data[3*j+1]=kernel_workloads::bits(value);
                data[3*j+2]=kernel_workloads::bits(delta);
                data[3*j+3]=enabled;
                if(n<=32 && j<n && (uint64_t)j<budget && (fn || enabled)) {
                    value+=delta;
                    if(!fn && value<0) delta=-delta;
                    enabled=false;
                }
                model[3*j+1]=kernel_workloads::bits(value);
                model[3*j+2]=kernel_workloads::bits(delta);
                model[3*j+3]=enabled;
            }
            auto expected=data;
            uint64_t args[]={(uintptr_t)(data.data()+1),(uint64_t)n};
            uint64_t refs[]={(uintptr_t)(expected.data()+1),args[1]};
            Call a{args,123,budget,0},b{refs,123,budget,0};
            auto actual=execute(*m,fn,a),want=interpret(*m,fn,b);
            if(actual!=want || a.result!=b.result || a.fuel!=b.fuel || a.error_line!=b.error_line ||
               a.error_function!=b.error_function || data!=expected || data!=model)
                throw std::runtime_error("record update mismatch n="+std::to_string(n)+
                                         " budget="+std::to_string(budget));
            ++cases;
        }
    }
    return cases;
}

// A remainder may reuse a division only if the division actually ran and
// neither operand changed. The MIN / -1 trap does not apply to MIN % -1.
static unsigned check_divmod() {
    auto m=compile(R"(
        export i64 both(i64 x,i64 d,i64 next) {
            i64 q=x/d;
            i64 r=x%d;
            return q*5+r;
        }
        export i64 change(i64 x,i64 d,i64 next) {
            i64 q=x/d;
            d=next;
            i64 r=x%d;
            return q*5+r;
        }
        export i64 guarded(i64 x,i64 d,i64 next) {
            i64 q=0;
            if(next>0) {q=x/d;}
            i64 r=x%d;
            return q*5+r;
        }
    )","divmod.sqk");
    unsigned cases=0;
    const int64_t values[]={INT64_MIN,-31,-1,0,1,7,INT64_MAX};
    for(int64_t x:values) for(int64_t d:values) for(int64_t next:values) for(size_t fn=0;fn<3;++fn) {
        uint64_t args[]={uint64_t(x),uint64_t(d),uint64_t(next)};
        Call a{args,123,5,0},b=a;
        auto status=execute(*m,fn,a),oracle=interpret(*m,fn,b);
        bool divide=fn!=2 || next>0;
        int64_t mod=fn==1?next:d;
        bool fail=(divide && (!d || (x==INT64_MIN && d==-1))) || !mod;
        uint64_t want=123;
        if(!fail) {
            uint64_t q=divide?uint64_t(x/d):0;
            want=5*q+(mod==-1?0:uint64_t(x%mod));
        }
        if(status!=oracle || status!=(fail?ArithmeticError:Success) || a.result!=want ||
           a.result!=b.result || a.fuel!=5 || b.fuel!=5 || a.error_line!=b.error_line ||
           a.error_function!=b.error_function)
            throw std::runtime_error("division and remainder mismatch");
        ++cases;
    }
    return cases;
}

static unsigned check_constant_products() {
    unsigned cases=0;
    for(int k:{2,3,5,9,-3,17,INT32_MIN}) {
        std::string scale=std::to_string(k);
        auto m=compile("export i64 left(i64 x){return "+scale+"*x;}"
                       "export i64 right(i64 x){return x*("+scale+");}","scale.sqk");
        for(uint64_t x:{uint64_t(0),uint64_t(1),uint64_t(INT64_MAX),uint64_t(1)<<63,UINT64_MAX}) {
            for(size_t fn=0;fn<2;++fn) {
                Call a{&x,0,5,0},b=a;
                if(execute(*m,fn,a)!=Success || interpret(*m,fn,b)!=Success ||
                   a.result!=x*uint64_t(k) || a.result!=b.result || a.fuel!=5)
                    throw std::runtime_error("constant product mismatch");
                ++cases;
            }
        }
    }
    return cases;
}

static unsigned check_constant_division() {
    unsigned cases=0;
    std::mt19937_64 random(0x7265636970ULL);
    const int64_t divisors[]={1,2,3,4,5,7,11,16,31,97,257,65535,65536,1073741825,2147483647,
                              int64_t(1)<<31,int64_t(1)<<32,int64_t(1)<<48,int64_t(1)<<62};
    for(int64_t d:divisors) {
        std::string divisor=std::to_string(d);
        auto module=compile(
            "export i64 checked(inout i64 a[1],i64 x) {require(x>=0);"
            "a[0]=x%"+divisor+";return x/"+divisor+";}"
            "export i64 signed_input(inout i64 a[1],i64 x) {"
            "a[0]=x%"+divisor+";return x/"+divisor+";}"
            "export i64 loop(inout i64 a[1],i64 x) {i64 sum=0;"
            "for(i64 i=0;i<16;i+=1){sum+=i%"+divisor+";sum+=x*3;}"
            "a[0]=sum;return sum;}","constant-division.sqk");
        int64_t multiple=(INT64_MAX/d)*d;
        std::vector<int64_t> inputs={INT64_MIN,-d-1,-d,1-d,-1,0,1,d-1,d,d+1,multiple-1,multiple,INT64_MAX};
        for(int j=0;j<96;++j) inputs.push_back(integer(random()));
        for(int64_t x:inputs) for(size_t fn=0;fn<3;++fn) {
            uint64_t cell=123,other=123;
            uint64_t args[]={(uintptr_t)&cell,(uint64_t)x},refs[]={(uintptr_t)&other,(uint64_t)x};
            Call a{args,99,20,0},b{refs,99,20,0};
            auto status=execute(*module,fn,a),expected=interpret(*module,fn,b);
            if(status!=expected || a.result!=b.result || cell!=other || a.fuel!=b.fuel ||
               a.error_line!=b.error_line || a.error_function!=b.error_function ||
               (fn<2 && (fn==1 || x>=0) && (status!=Success || integer(a.result)!=x/d || integer(cell)!=x%d)))
                throw std::runtime_error("constant division mismatch d="+divisor+" x="+std::to_string(x));
            ++cases;
        }
    }
    return cases;
}

// Keep more floating-point values live across a library call than either
// target has registers. The loop-free kernel must leave its fuel untouched.
static unsigned check_fp_pressure() {
    std::string source="export f64 run(in f64 a[40],i64 n,f64 z) {require(n>=0 && n<=8192);";
    for(int i=0;i<40;++i) {
        std::string k=std::to_string(i);
        source+="f64 v"+k+"=a["+k+"]+z;";
    }
    source+="f64 total=sin(z);";
    for(int i=39;i>=0;--i) source+="total+=v"+std::to_string(i)+";";
    auto module=compile(source+"return total;}","fp-pressure.sqk");
    unsigned cases=0;
    for(int n:{-1,0,8191,8192,8193}) for(double z:{-0.75,-0.,0.25,1.5}) {
        uint64_t data[40];
        double total=std::sin(z);
        for(int j=39;j>=0;--j) {
            double x=(j*17%41-20)*0.125;
            data[j]=kernel_workloads::bits(x);
            total+=x+z;
        }
        uint64_t args[]={(uintptr_t)data,(uint64_t)n,kernel_workloads::bits(z)};
        Call a{args,123,7,0},b=a;
        auto actual=execute(*module,0,a),want=interpret(*module,0,b);
        bool valid=n>=0 && n<=8192;
        if(actual!=want || actual!=(valid?Success:RequirementError) || a.result!=b.result ||
           a.result!=(valid?kernel_workloads::bits(total):123) || a.fuel!=7 ||
           a.error_line!=b.error_line || a.error_function!=b.error_function)
            throw std::runtime_error("floating-point spill mismatch");
        ++cases;
    }
    return cases;
}

// A memory operand must be read at its original point, including when
// the preceding store aliases it or a bounds check stops the function.
static unsigned check_memory_operands() {
    auto m=compile(R"(
        export f64 mix(inout f64 a[4], i64 j, f64 x) {
            a[0] = x - a[j];
            a[1] = x / a[j];
            if (x < 0.0) { a[2] = x * a[j]; }
            return x + a[j];
        }
    )","memory-operands.sqk");
    unsigned cases=0;
    for(int j=-1;j<=4;++j) for(double x:{-3.5,-0.125,0.25,7.}) {
        std::vector<uint64_t> data;
        double model[]={0.25,-0.0,1.5,-2.0};
        for(double v:model) data.push_back(kernel_workloads::bits(v));
        auto expected=data;
        uint64_t args[]={(uintptr_t)data.data(),(uint64_t)j,kernel_workloads::bits(x)};
        uint64_t refs[]={(uintptr_t)expected.data(),args[1],args[2]};
        Call a{args,123,1,0},b{refs,123,1,0};
        auto actual=execute(*m,0,a),want=interpret(*m,0,b);
        if(actual!=want || data!=expected || a.result!=b.result || a.error_line!=b.error_line ||
           a.error_function!=b.error_function || a.fuel!=b.fuel)
            throw std::runtime_error("memory operand differential mismatch");
        if(j>=0 && j<4) {
            model[0]=x-model[j];
            model[1]=x/model[j];
            if(x<0) model[2]=x*model[j];
            for(int k=0;k<4;++k)
                if(data[k]!=kernel_workloads::bits(model[k])) throw std::runtime_error("memory operand store");
            if(actual!=Success || a.result!=kernel_workloads::bits(x+model[j]))
                throw std::runtime_error("memory operand result");
        } else if(actual!=BoundsError || a.result!=123) throw std::runtime_error("memory operand bounds");
        ++cases;
    }
    return cases;
}

static unsigned check_comparisons() {
    auto module=compile(R"(
        export i64 compare(f64 a, f64 b) {
            i64 mask=0;
            if(a==b) {mask+=1;}
            if(a!=b) {mask+=2;}
            if(a<=b) {mask+=4;}
            if(a>=b) {mask+=8;}
            if(a<b) {mask+=16;}
            if(a>b) {mask+=32;}
            return mask;
        }
        export bool interval(f64 a, f64 b) {return a>=-1.0 && a<=b && b<=1.0;}
    )","compare.sqk");
    unsigned cases=0;
    const double values[]={-INFINITY,-2.,-1.,-0.,0.,0.5,1.,2.,INFINITY,NAN};
    for(double a:values) for(double b:values) for(size_t fn=0;fn<2;++fn) {
        uint64_t args[]={kernel_workloads::bits(a),kernel_workloads::bits(b)};
        Call call{args,0,1,0};
        uint64_t want=fn?(a>=-1 && a<=b && b<=1):
            (a==b)+2*(a!=b)+4*(a<=b)+8*(a>=b)+16*(a<b)+32*(a>b);
        if(execute(*module,fn,call)!=Success || call.result!=want)
            throw std::runtime_error("floating comparison mismatch");
        ++cases;
    }
    return cases;
}

// Generate different expressions/control-flow shapes, not merely different
// inputs to one expression. Unsigned arithmetic models specified i64 wrapping.
int main() {
    if(!supported())return 77;
    try {
        std::mt19937_64 random(0x6b65726e656cULL);
        unsigned cases=check_control_flow()+check_comparisons()+check_fills()+check_array_copies()+
                       check_dynamic_transfers()+check_conditional_add()+check_loop_choices()+check_ranges_and_choices()+
                       check_branch_loops()+
                       check_record_scans()+check_record_updates()+check_record_streams()+check_field_updates()+
                       check_cyclic_arrays()+
                       check_local_cells()+
                       check_divmod()+check_constant_products()+check_constant_division()+
                       check_fp_pressure()+check_memory_operands();
        for(int program=0;program<24;++program) {
            const int locals=12+program%7;std::vector<uint64_t> coefficients;
            std::string source="export i64 generated(i64 x, i64 y, i64 count) {\n";
            for(int i=0;i<locals;++i){uint64_t coefficient=1+random()%31;coefficients.push_back(coefficient);
                source+="i64 v"+std::to_string(i)+" = x * "+std::to_string(coefficient)+" + y;\n";}
            source+="i64 result = 0;\nfor (i64 i = 0; i < count; i += 1) {\n";
            source+="for (i64 j = 0; j < 3; j += 1) {\n";
            for(int i=0;i<locals;++i) {
                std::string v="v"+std::to_string(i);
                source+="if ("+v+" < 0) { result += "+v+" * (j + 1); } else { result -= "+v+"; }\n";
            }
            source+="if (x == 0 || (y != 0 && x / y == 1)) { return result; }\n}}\nreturn result; }";
            auto m=compile(source,"generated-"+std::to_string(program)+".sqk");
            for(int input=0;input<32;++input) {
                uint64_t x=input==0?0:random(),y=input==1?0:random(),count=random()%5;
                uint64_t args[]={x,y,count};Call native{args,0,1000,0},oracle{args,0,1000,0};
                auto status=execute(*m,0,native),reference=interpret(*m,0,oracle);
                if(status!=reference||native.result!=oracle.result||native.fuel!=oracle.fuel||native.error_line!=oracle.error_line)
                    throw std::runtime_error("generated native/reference mismatch");
                uint64_t result=0;bool done=false;
                for(uint64_t i=0;i<count&&!done;++i)for(uint64_t j=0;j<3&&!done;++j) {
                    for(auto coefficient:coefficients){uint64_t v=x*coefficient+y;if(integer(v)<0)result+=v*(j+1);else result-=v;}
                    // The random inputs cannot select MIN/-1 here, but avoid UB
                    // in the independent model if the generator ever changes.
                    if(integer(x)==INT64_MIN&&integer(y)==-1)throw std::runtime_error("unsupported model input");
                    done=x==0||(y!=0&&integer(x)/integer(y)==1);
                }
                if(status!=Success||native.result!=result)throw std::runtime_error("generated C++ model mismatch");
                for(uint64_t fuel:{0,1,2,4}) {
                    native={args,0,fuel,0};oracle={args,0,fuel,0};
                    status=execute(*m,0,native);reference=interpret(*m,0,oracle);
                    if(status!=reference||native.result!=oracle.result||native.fuel!=oracle.fuel||native.error_line!=oracle.error_line)
                        throw std::runtime_error("generated fuel mismatch");
                    ++cases;
                }
                ++cases;
            }
        }
        std::cout<<cases<<" generated arithmetic/control-flow cases passed\n";
    }catch(const std::exception &e){std::cerr<<e.what()<<"\n";return 1;}
}
