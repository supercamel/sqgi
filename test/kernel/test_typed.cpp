#include "kernel/kernel.h"
#include <cmath>
#include <cstring>
#include <iostream>
#include <map>
#include <stdexcept>
#include <vector>
using namespace sqkernel;
static void check(bool value,const char *message) { if(!value) throw std::runtime_error(message); }
static size_t find(const Module &m,const std::string &name) {
    for(size_t i=0;i<m.functions.size();++i) if(m.functions[i].name==name) return i;
    throw std::runtime_error("missing function");
}
int main() {
    if(!supported()) return 77;
    try {
        auto m=compile(R"(
            void store(inout i64 a[], i64 i, i64 v) { a[i]=v; }
            class State {
                i64 total;
                bool active;
                void add(i64 n) { if (this.active) { this.total+=n; } }
                i64 process(in i64 a[], inout i64 b[]) {
                    require(a.len()==b.len());
                    for (i64 i=0; i<a.len(); i+=1) {
                        this.add(a[i]); store(b,i,this.total);
                    }
                    return this.total;
                }
            };
            export i64 run(inout State s, in i64 a[], inout i64 b[]) { return s.process(a,b); }
            export void fail(inout State s, inout i64 a[], i64 index) { s.add(7); store(a,index,99); }
        )","typed-native.sqk");
        size_t cases=0;
        for(size_t length: {size_t(0),size_t(1),size_t(2),size_t(7),size_t(31),size_t(257)}) {
            std::vector<uint64_t> input(length);
            for(size_t i=0;i<length;++i) input[i]=(uint64_t)((int64_t)(i%9)-4);
            for(bool active: {false,true}) for(uint64_t fuel: {uint64_t(0),uint64_t(1),uint64_t(7),uint64_t(1000)}) {
                uint64_t state[]={3,(uint64_t)active}, oracle[]={3,(uint64_t)active};
                std::vector<uint64_t> out(length+2,0x12345678), expected=out;
                uint64_t args[]={(uint64_t)(uintptr_t)state,(uint64_t)(uintptr_t)input.data(),(uint64_t)(uintptr_t)(out.data()+1),length,length};
                uint64_t ref[]={(uint64_t)(uintptr_t)oracle,(uint64_t)(uintptr_t)input.data(),(uint64_t)(uintptr_t)(expected.data()+1),length,length};
                Call a{args,0,fuel,0},b{ref,0,fuel,0};
                size_t index=find(*m,"run");
                auto status=execute(*m,index,a), reference=interpret(*m,index,b);
                check(status==reference && a.result==b.result && a.fuel==b.fuel && a.error_line==b.error_line,"native/interpreter status mismatch");
                check(state[0]==oracle[0] && state[1]==oracle[1] && out==expected,"native/interpreter effects mismatch");
                check(out.front()==0x12345678 && out.back()==0x12345678,"array canary overwritten");
                if(fuel>=length+1) {
                    uint64_t total=3;
                    for(size_t i=0;i<length;++i) { if(active) total+=input[i]; check(out[i+1]==total,"independent prefix model mismatch"); }
                    check(status==Success && a.result==total && state[0]==total,"independent state model mismatch");
                } else check(status==BudgetError,"missing budget error");
                ++cases;
            }
            for(uint64_t index: {uint64_t(-1),(uint64_t)length,uint64_t(INT64_MAX)}) {
                uint64_t state[]={4,1}; std::vector<uint64_t> data(length+2,17);
                uint64_t args[]={(uint64_t)(uintptr_t)state,(uint64_t)(uintptr_t)(data.data()+1),index,length};
                Call call{args,0,1000,0};
                check(execute(*m,find(*m,"fail"),call)==BoundsError,"runtime bounds not enforced");
                check(state[0]==11,"method mutation lost or replayed on failure");
                for(auto value:data) check(value==17,"out-of-bounds write escaped");
                ++cases;
            }
        }
        auto locals=compile(R"(
            class Acc {
                i64 value;
                i64 add(i64 n) {this.value+=n;return this.value;}
            };
            i64 work(i64 n) {i64 a[3]; a[0]=n; a[2]=2; Acc c; return c.add(a[0]+a[1]+a[2]);}
            export i64 run(inout i64 out[1],i64 n,i64 index) {
                Acc total;
                for(i64 i=0;i<n;i+=1) {
                    Acc fresh; i64 scratch[4];
                    require(fresh.value==0 && scratch[3]==0);
                    fresh.add(work(i)); total.add(fresh.value);
                    scratch[3]=total.value; out[0]=scratch[index];
                }
                return total.value;
            }
        )","local-state.sqk");
        for(uint64_t n: {0,1,2,7,21}) for(int64_t index: {-1,0,3,4}) for(uint64_t fuel: {0,1,7,100}) {
            uint64_t output[]={123,19,456}, reference[]={123,19,456};
            uint64_t args[]={(uint64_t)(uintptr_t)&output[1],n,(uint64_t)index};
            uint64_t ref[]={(uint64_t)(uintptr_t)&reference[1],n,(uint64_t)index};
            Call a{args,0,fuel,0}, b{ref,0,fuel,0};
            size_t fn=find(*locals,"run");
            auto status=execute(*locals,fn,a), expected=interpret(*locals,fn,b);
            check(status==expected && a.result==b.result && a.fuel==b.fuel && a.error_line==b.error_line,"local storage execution mismatch");
            for(size_t i=0;i<3;++i) check(output[i]==reference[i],"local storage external effects mismatch");
            check(output[0]==123 && output[2]==456,"local storage escaped output bounds");
            if(fuel>=n+1 && (n==0 || index==0 || index==3)) {
                uint64_t sum=n*(n+3)/2;
                check(status==Success && a.result==sum,"independent local-state model");
                check(output[1]==(n==0?19:index==0?0:sum),"independent local-array model");
            }
            ++cases;
        }
        // Exercise the entire public parameter limit plus hidden runtime lengths.
        std::string source="export i64 many(";
        for(size_t i=0;i<MaxParameters;++i) { if(i) source+=","; source+="in i64 a"+std::to_string(i)+"[]"; }
        source+=") { return ";
        for(size_t i=0;i<MaxParameters;++i) { if(i) source+="+"; source+="a"+std::to_string(i)+".len()"; }
        source+="; }";
        auto many=compile(source,"many-lengths.sqk");
        std::vector<uint64_t> args(MaxParameters*2,0);
        uint64_t total=0;
        for(size_t i=0;i<MaxParameters;++i) { args[MaxParameters+i]=i; total+=i; }
        Call call{args.data(),0,1000,0};
        check(execute(*many,0,call)==Success && call.result==total,"hidden ABI length slots truncated");

        // Struct methods (mutating + read-only `in` methods, element calls, helper `in`/`inout` struct params, local struct arrays).
        auto sm=compile(R"(
            struct Vec2 {
                i64 x;
                i64 y;
                in i64 dot(in Vec2 other) { return this.x*other.x + this.y*other.y; }
                in i64 norm2() { return this.dot(this); }
                void add_scaled(in Vec2 other, i64 k) { this.x += other.x*k; this.y += other.y*k; }
            };
            void bump(inout Vec2 v, i64 dx) { v.x += dx; }
            export i64 step_vecs(inout Vec2 dst[], in Vec2 src[], i64 k) {
                require(dst.len()==src.len());
                Vec2 acc[1];
                for (i64 i=0; i<dst.len(); i+=1) {
                    dst[i].add_scaled(src[i], k);
                    bump(dst[i], 1);
                    acc[0].x += dst[i].norm2();
                    acc[0].y += src[i].dot(dst[i]);
                }
                return acc[0].x + acc[0].y;
            }
            export i64 oob_method(inout Vec2 dst[], i64 idx) {
                return dst[idx].norm2();
            }
        )","struct-methods.sqk");
        {
            for(size_t length: {size_t(0),size_t(1),size_t(4),size_t(13)}) {
                std::vector<uint64_t> dst(length*2+2, 0x55AA), oracle=dst;
                std::vector<uint64_t> src(length*2, 0);
                for(size_t i=0;i<length;++i) {
                    dst[1+i*2]=i+1; dst[1+i*2+1]=i+2;
                    oracle[1+i*2]=i+1; oracle[1+i*2+1]=i+2;
                    src[i*2]=i+3; src[i*2+1]=i+4;
                }
                uint64_t a_args[]={(uint64_t)(uintptr_t)(dst.data()+1),(uint64_t)(uintptr_t)src.data(),3,length,length};
                uint64_t b_args[]={(uint64_t)(uintptr_t)(oracle.data()+1),(uint64_t)(uintptr_t)src.data(),3,length,length};
                Call ca{a_args,0,1000,0}, cb{b_args,0,1000,0};
                size_t fn=find(*sm,"step_vecs");
                auto sa=execute(*sm,fn,ca), sb=interpret(*sm,fn,cb);
                check(sa==Success && sa==sb && ca.result==cb.result && ca.fuel==cb.fuel,"struct method native/interpreter mismatch");
                check(dst==oracle && dst.front()==0x55AA && dst.back()==0x55AA,"struct method effects/canary mismatch");
                ++cases;
            }
            uint64_t single[]={10,20};
            for(int64_t bad: {int64_t(-1), int64_t(1), int64_t(99)}) {
                uint64_t a_args[]={(uint64_t)(uintptr_t)single,(uint64_t)bad,1};
                Call ca{a_args,0,100,0}, cb{a_args,0,100,0};
                size_t fn=find(*sm,"oob_method");
                check(execute(*sm,fn,ca)==BoundsError && interpret(*sm,fn,cb)==BoundsError,"struct method bounds check failed");
                ++cases;
            }
            auto expect_fail=[](const std::string &src,const std::string &needle,ImportResolver res=nullptr) {
                bool threw=false;
                try { compile(src,"reject.sqk",res); }
                catch(const std::exception &e) {
                    threw=true;
                    if(std::string(e.what()).find(needle)==std::string::npos)
                        throw std::runtime_error("unexpected error: "+std::string(e.what())+" (wanted: "+needle+")");
                }
                check(threw,("expected compile error: "+needle).c_str());
            };
            expect_fail("struct S{i64 x; void inc(){this.x+=1;}}; export void f(in S a[]){ a[0].inc(); }",
                        "cannot pass in parameter to mutable");
            expect_fail("struct S{i64 x; in void bad(){this.x=1;}}; export void f(in S a[]){ a[0].bad(); }",
                        "cannot write an in parameter");
            expect_fail("struct S{i64 x; void mix(inout S o[]){this.x+=o[0].x;}}; export void f(inout S a[]){ a[0].mix(a); }",
                        "overlapping mutable");
            expect_fail("struct S{i64 x; void mix(in S o[]){this.x+=o[0].x;}}; export void f(inout S a[]){ a[0].mix(a); }",
                        "overlapping mutable");

            // Import directive: diamond deduplication, cross-file calls, circular detection, error file:line reporting.
            std::map<std::string,std::string> vfs={
                {"common.sqk", "struct Pair { i64 a; i64 b; in i64 sum() { return this.a + this.b; } };"},
                {"left.sqk",   "import \"common.sqk\";\ni64 left_val(in Pair p) { return p.sum() + 10; }"},
                {"right.sqk",  "import \"common.sqk\";\ni64 right_val(in Pair p) { return p.sum() * 2; }"},
                {"cyc_a.sqk",  "import \"cyc_b.sqk\";"},
                {"cyc_b.sqk",  "import \"cyc_a.sqk\";"},
                {"bad.sqk",    "\n\ni64 broken() { return 1 + 2.0; }"}
            };
            ImportResolver mem_res=[&](const std::string &,const std::string &imp,std::string &resolved,std::string &src,std::string &err)->bool {
                auto it=vfs.find(imp);
                if(it==vfs.end()) { err="missing "+imp; return false; }
                resolved=imp; src=it->second; return true;
            };
            auto imp_mod=compile(
                "import \"left.sqk\";\nimport \"right.sqk\";\n"
                "export i64 combine(in Pair p[1]) { return left_val(p[0]) + right_val(p[0]); }\n",
                "main.sqk", mem_res);
            uint64_t pair[]={3,4};
            uint64_t ia[]={(uint64_t)(uintptr_t)pair};
            Call ca{ia,0,100,0}, cb{ia,0,100,0};
            check(execute(*imp_mod,find(*imp_mod,"combine"),ca)==Success && ca.result==31,"imported diamond kernel wrong result");
            check(interpret(*imp_mod,find(*imp_mod,"combine"),cb)==Success && cb.result==31,"imported diamond interpreter wrong result");
            expect_fail("import \"cyc_a.sqk\";\nexport i64 f(){return 0;}","circular import",mem_res);
            expect_fail("import \"nope.sqk\";\nexport i64 f(){return 0;}","missing nope.sqk",mem_res);
            expect_fail("import \"common.sqk\";\nexport i64 f(){return 0;}","unavailable without a file loader",nullptr);
            expect_fail("import \"bad.sqk\";\nexport i64 f(){return 0;}","bad.sqk:3:",mem_res);
            ++cases;

            // Squirrel-style syntax: function, local (inferred + explicit), field: type, in function,
            // else if, ++/--, optional semicolons, and mixed-style compatibility.
            auto sq_mod=compile(R"(
                struct Pt {
                    x: i64
                    y: i64

                    in function norm2(): i64 {
                        return this.x * this.x + this.y * this.y
                    }

                    function step(dx: i64, dy: i64) {
                        this.x += dx
                        this.y += dy
                    }
                }

                class Counter {
                    n: i64
                    function inc() {
                        this.n++
                    }
                }

                function classify(v: i64): i64 {
                    if (v < 0) {
                        return -1
                    } else if (v == 0) {
                        return 0
                    } else {
                        return 1
                    }
                }

                export function run_sq(inout pts: Pt[], in weights: i64[]): i64 {
                    require(pts.len() == weights.len())
                    local c: Counter
                    local scratch: i64[2]
                    local total = 0
                    local bias: i64 = 1
                    for (local i = 0; i < pts.len(); i++) {
                        pts[i].step(weights[i], bias)
                        c.inc()
                        scratch[0] += pts[i].norm2()
                        total += classify(weights[i])
                    }
                    for (local j = c.n; j > 0; j--) {
                        scratch[1]++
                    }
                    return scratch[0] + scratch[1] + total
                }
            )","sq-style.sqk");
            uint64_t spts[]={1,2, 3,4, (uint64_t)-1,0}, spts_ref[]={1,2, 3,4, (uint64_t)-1,0};
            uint64_t sw[]={(uint64_t)-2, 0, 5};
            uint64_t sqa[]={(uint64_t)(uintptr_t)spts,(uint64_t)(uintptr_t)sw,3,3};
            uint64_t sqb[]={(uint64_t)(uintptr_t)spts_ref,(uint64_t)(uintptr_t)sw,3,3};
            Call sqca{sqa,0,1000,0}, sqcb{sqb,0,1000,0};
            size_t sqfn=find(*sq_mod,"run_sq");
            check(execute(*sq_mod,sqfn,sqca)==Success && interpret(*sq_mod,sqfn,sqcb)==Success,"sq-style execution failed");
            check(sqca.result==sqcb.result && sqca.fuel==sqcb.fuel,"sq-style native/interpreter mismatch");
            for(size_t i=0;i<6;++i) check(spts[i]==spts_ref[i],"sq-style effects mismatch");
            expect_fail("export function bad(x: f64) { x++ }","increment/decrement requires i64");
            ++cases;

            // Const declarations (module + local + array extents + built-in math constants)
            // and Squirrel standard math builtins (abs/min/max/clamp/lerp/sign/deg2rad/rad2deg/wrap).
            auto cm=compile(R"(
                const N = 4
                const TWO_PI: f64 = PI * 2.0
                const NEG_BASE = -10

                export function test_consts_i64(in a: i64[N]): i64 {
                    const OFFSET = 2 + 3 * 2
                    local buf: i64[N]
                    local acc = 0
                    for (local i = 0; i < N; i++) {
                        buf[i] = clamp(a[i], NEG_BASE, OFFSET)
                        acc += abs(buf[i]) + min(a[i], 5) + max(a[i], -5) + sign(a[i]) + wrap(a[i], 7)
                    }
                    return acc
                }

                export function test_math_f64(x: f64): f64 {
                    local d = rad2deg(deg2rad(x))
                    local c = clamp(d, -90.0, 90.0)
                    local l = lerp(0.0, 10.0, 0.25)
                    local s = sign(x)
                    local w = wrap(-1.5, 4.0)
                    local m = min(TAU, TWO_PI) + max(E, SQRT2) + HALF_PI - LN2 + LN10
                    return c + l + s + w + m
                }

                export function bad_wrap(x: i64, p: i64): i64 {
                    return wrap(x, p)
                }
            )","consts-math.sqk");
            {
                uint64_t arr[]={(uint64_t)-15, 0, 3, 20};
                uint64_t a[]={(uint64_t)(uintptr_t)arr};
                Call ca{a,0,1000,0}, cb{a,0,1000,0};
                size_t fn=find(*cm,"test_consts_i64");
                check(execute(*cm,fn,ca)==Success && interpret(*cm,fn,cb)==Success,"const/math i64 failed");
                check(ca.result==cb.result,"const/math i64 native/interpreter mismatch");

                double xv=-120.0; uint64_t xbits=0; memcpy(&xbits,&xv,8);
                uint64_t fa[]={xbits};
                Call fca{fa,0,1000,0}, fcb{fa,0,1000,0};
                size_t ffn=find(*cm,"test_math_f64");
                check(execute(*cm,ffn,fca)==Success && interpret(*cm,ffn,fcb)==Success,"const/math f64 failed");
                double r1=0,r2=0; memcpy(&r1,&fca.result,8); memcpy(&r2,&fcb.result,8);
                check(fabs(r1-r2)<1e-12,"const/math f64 native/interpreter mismatch");

                uint64_t wa[]={5, 0};
                Call wca{wa,0,100,0}, wcb{wa,0,100,0};
                size_t wfn=find(*cm,"bad_wrap");
                check(execute(*cm,wfn,wca)==RequirementError && interpret(*cm,wfn,wcb)==RequirementError,"wrap(x,0) require failed");

                expect_fail("const X = 5\nexport function f() { X = 6 }","cannot assign to const");
                expect_fail("const X = 1\nconst X = 2\nexport function f() {}","duplicate const");
                ++cases;
            }
        }
        std::cout<<"typed modules: "<<cases<<" state/array cases and maximum hidden ABI passed\n";
        return 0;
    } catch(const std::exception &e) { std::cerr<<e.what()<<"\n"; return 1; }
}
