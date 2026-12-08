#include "sqpcheader.h"
#include "sqvm.h"
#ifdef SQ_ENABLE_JIT
#include "jit/sqjit_context.h"
#include "jit/sqjit_observe.h"
#include "jit/sqjit_platform.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqtable.h"
#endif
#include <stdio.h>

int main()
{
    int failures = 0;
    for(int enabled = 0; enabled < 2; ++enabled) {
        SQVM *v = sq_open(64);
#ifdef SQ_ENABLE_JIT
        sqjit_context(v->_sharedstate).enabled = enabled != 0;
        sqjit_context(v->_sharedstate).threshold = 1;
        sqjit_observe_enable(v);
#endif
        const SQChar *source = _SC(R"SQ(
            function check(c, message) { if(!c) throw message }
            foreach(value in [0, -7, 9223372036854775807])
                check(typeof value=="integer", "cached integer type name");
            foreach(value in [0.0, -0.0, 1.25, 1.0/0.0, 0.0/0.0])
                check(typeof value=="float", "cached float type name");
            local typeCalls=0;
            class TypeProbe {
                function _typeof() { typeCalls++; return "custom" }
            }
            check(typeof TypeProbe()=="custom" && typeCalls==1, "typeof metamethod preserved");
            foreach(pair in [[null,"null"],[true,"bool"],["s","string"],
                             [[],"array"],[{},"table"],[function(){},"function"]])
                check(typeof pair[0]==pair[1], "other type names preserved");
            function remainder(a,b) { return a%b }
            function compound(a,b) { a%=b; return a }
            foreach(f in [remainder,compound]) {
                check(f(17,5)==2 && f(-17,5)==-2 && f(17,-5)==2, "signed remainder");
                local caught=false;
                try { f(19,0) } catch(e) { caught=true }
                check(caught, "integer remainder must propagate division-by-zero errors");
                caught=false; try { f(19,"bad") } catch(e) { caught=true }
                check(caught, "remainder must propagate invalid operand errors");
                local minimum=-9223372036854775807-1;
                check(f(minimum,-1)==0 && f(minimum,3)==-2, "full-width minimum remainder");
                check(f(9223372036854775807,17)==8, "full-width maximum remainder");
                check(f(17.5,5)==2.5 && f(-17,5.5)==-0.5, "mixed floating remainder");
            }
            function loop_remainder(a,b,n) { local s=0; for(local i=0;i<n;i++) s+=a%b; return s }
            check(loop_remainder(17,5,20)==40 && loop_remainder(-17,5,20)==-40,
                "dynamic divisor in a native loop");
            class Modular {
                function _modulo(other) { return other+100 }
            }
            check(remainder(Modular(),7)==107, "overloaded remainder fallback");
            function read(a,k) { return a[k] }
            function write(a,k,v) { return a[k]=v }
            local a=[11,22,33];
            for(local j=0;j<8;j++) {
                check(read(a,1)==22 && read(a,1.9)==22, "integer and float array indices");
                check(write(a,0,41)==41 && a[0]==41, "array write result");
            }
            foreach(k in [-1,3,9223372036854775807]) {
                local caught=false; try { read(a,k) } catch(e) { caught=true }
                check(caught, "read bounds fallback");
                caught=false; try { write(a,k,99) } catch(e) { caught=true }
                check(caught && a[2]==33, "write bounds fallback");
            }
            local owner=[7]; a[0]=owner.weakref();
            check(read(a,0)==owner, "array reads dereference weakrefs");
            function dead_reference() { local value=[7]; return value.weakref() }
            a[0]=dead_reference(); check(read(a,0)==null, "dead array weakref");
            a[0]=a; check(read(a,0)==a, "array receiver aliases its value"); a[0]=null;
            local delegate={field=7}, t={}; t.setdelegate(delegate);
            check(write(t,"field",13)==13 && delegate.field==13, "delegated setter");
            local calls=0;
            local proxy={}; proxy.setdelegate({
                _get=function(k) { calls++; return k.len() },
                _set=function(k,v) { calls+=v }
            });
            check(read(proxy,"abc")==3, "get metamethod");
            check(write(proxy,"abc",4)==4 && calls==5, "set metamethod");
            class Record {
                count=0; writes=0;
                function _set(k,v) { this.writes+=v }
            }
            local record=Record();
            check(write(record,"count",9)==9 && record.count==9 && record.writes==0,
                "existing instance fields bypass _set");
            write(record,"missing",3); check(record.writes==3, "missing instance fields use _set");

            // Integer boundary, bitwise, logical, and IEEE 754 float edge cases
            local imin=-9223372036854775807-1, imax=9223372036854775807;
            check(imin < imax && imin <= imin && imax > imin && imax >= imax, "int64 min/max compare");
            check((imin <=> imax) == -1 && (imax <=> imin) == 1 && (imin <=> imin) == 0, "int64 3way compare");
            check((imin & 1) == 0 && (imax & 1) == 1 && (0xF0 | 0x0F) == 0xFF && (0xFF ^ 0x0F) == 0xF0, "bitwise ops");
            check((1 << 3) == 8 && (-8 >> 1) == -4 && (-1 >>> 60) == 15 && (~0) == -1, "shift and bnot");
            check(!0 && !false && !null && !0.0 && !(-0.0) && !(!1) && !(!true) && !(!"a"), "logical not");
            local nan = 0.0 / 0.0, inf = 1.0 / 0.0, ninf = -1.0 / 0.0;
            check(nan != nan && !(nan == nan), "NaN equality");
            // Squirrel ObjCmp orders NaN > non-NaN (res = (a < b) ? -1 : 1)
            check(!(nan < 0.0) && (nan > 0.0) && !(nan <= 0.0) && (nan >= 0.0), "NaN Squirrel ObjCmp relational");
            check(-0.0 == 0.0 && !(-0.0 != 0.0) && !(-0.0 < 0.0), "signed zero");
            check(ninf < 0.0 && 0.0 < inf && ninf < inf, "infinity ordering");

            // Compound arithmetic on locals and fields
            local ca = 10; ca += 5; ca -= 3; ca *= 4; ca /= 6; ca %= 5;
            check(ca == 3, "compound arithmetic");

            // Uninterned strings (from slice/tolower/toupper/join/split) as keys, in ==, and in switch
            local u_slice = "xxhelloyy".slice(2, 7);
            local u_lower = "HELLO".tolower();
            local u_upper = "hello".toupper();
            check(u_slice == "hello" && u_lower == "hello" && u_slice == u_lower, "uninterned equality");
            check(u_upper == "HELLO" && u_slice != u_upper, "uninterned inequality");
            local stbl = {};
            stbl[u_slice] <- 111;
            check(stbl["hello"] == 111 && stbl[u_lower] == 111, "uninterned string table key lookup");
            stbl["world"] <- 222;
            local u_world = "WORLD".tolower();
            check(stbl[u_world] == 222, "literal key lookup via uninterned string");
            local sw_hit = 0;
            switch(u_lower) {
                case "nope": sw_hit = 1; break;
                case "hello": sw_hit = 2; break;
                default: sw_hit = 3; break;
            }
            check(sw_hit == 2, "switch on uninterned string");
            check("abcdef".slice(-3) == "def" && "abcdef".slice(1, -1) == "bcde", "negative slice");
            check("ababa".find("ba") == 1 && "ababa".find("ba", 2) == 3 && "ababa".find("zz") == null, "string find");
            check("abc"[0] == 'a' && "abc"[2] == 'c', "string byte indexing");
            local scaught = false; try { "abc".slice(3, 1) } catch(e) { scaught = true }
            check(scaught, "inverted slice throws");
        )SQ");
        bool ok = SQ_SUCCEEDED(sq_compilebuffer(v, source, scstrlen(source), _SC("vm-hotpaths"), SQTrue));
        if(ok) { sq_pushroottable(v); ok = SQ_SUCCEEDED(sq_call(v, 1, SQFalse, SQTrue)); }
        if(!ok) {
            sq_getlasterror(v); const SQChar *error = NULL;
            if(SQ_SUCCEEDED(sq_getstring(v, -1, &error))) scprintf(_SC("FAIL: %s\n"), error);
            ++failures;
        }
#if defined(SQ_ENABLE_JIT) && SQJIT_HAS_X64_NATIVE
        if(enabled && ok) {
            SQObjectPtr callee;
            if(_table(v->_roottable)->Get(SQObjectPtr(SQString::Create(v->_sharedstate, _SC("remainder"))), callee)) {
                SQJitObservation observation = {};
                sqjit_observe_proto(_closure(callee)->_function, observation);
                if(!observation.frame.successes || !observation.direct.successes) {
                    puts("FAIL: dynamic remainder must exercise frame and direct native entries");
                    ++failures;
                }
            }
            else ++failures;
        }
#endif
        sq_close(v);
    }
    return failures ? 1 : 0;
}
