#include "sqpcheader.h"
#include "sqvm.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqarray.h"
#include "sqtable.h"
#include "sqclass.h"
#include "sqstring.h"
#include "jit/sqjit_context.h"
#include "jit/sqjit_observe.h"
#include "jit/sqjit_object_plan.h"
#include "jit/sqjit_numeric_ops.h"
#include "jit/sqjit_platform.h"
#include <sqstdmath.h>
#include <sqstdstring.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <limits>
#include <sstream>
#include <vector>

static bool run(SQVM *v,const char *source)
{
    SQInteger top=sq_gettop(v);
    bool ok=SQ_SUCCEEDED(sq_compilebuffer(v,source,scstrlen(source),_SC("object-plan"),SQTrue));
    if(ok) { sq_pushroottable(v); ok=SQ_SUCCEEDED(sq_call(v,1,SQFalse,SQTrue)); }
    if(!ok) { sq_getlasterror(v); const SQChar *message=NULL; if(SQ_SUCCEEDED(sq_getstring(v,-1,&message))) printf("FAIL: %s\n",message); }
    sq_settop(v,top); return ok;
}
static SQClosure *closure(SQVM *v,const char *name)
{
    sq_pushroottable(v); sq_pushstring(v,name,-1);
    SQClosure *result=NULL;
    if(SQ_SUCCEEDED(sq_get(v,-2))) {
        HSQOBJECT object; sq_getstackobj(v,-1,&object);
        if(sq_type(object)==OT_CLOSURE) result=_closure(object);
        sq_pop(v,1);
    }
    sq_pop(v,1); return result;
}
static bool call(SQVM *v,const char *name,SQInteger n,SQFloat &result)
{
    SQInteger top=sq_gettop(v); sq_pushroottable(v); sq_pushstring(v,name,-1);
    bool ok=SQ_SUCCEEDED(sq_get(v,-2));
    if(ok) { sq_pushroottable(v); sq_pushinteger(v,n); ok=SQ_SUCCEEDED(sq_call(v,2,SQTrue,SQTrue)); }
    if(ok) ok=SQ_SUCCEEDED(sq_getfloat(v,-1,&result));
    sq_settop(v,top); return ok;
}
static SQJitObservation observe(SQVM *v,const char *name)
{ SQJitObservation o={}; SQClosure *c=closure(v,name); if(c) sqjit_observe_proto(c->_function,o); return o; }
static SQJitObjectPlan *plan(SQVM *v,const char *name)
{
    SQClosure *c=closure(v,name);
    return c && c->_function->_jit && c->_function->_jit->_entry ? c->_function->_jit->_entry->_object_plan : NULL;
}

#if SQJIT_HAS_X64_NATIVE
static int constructor_calls;
static void count_constructors(HSQUIRRELVM, SQInteger event, const SQChar *, SQInteger, const SQChar *name)
{
    if(event=='c' && name && scstrcmp(name,_SC("constructor"))==0) ++constructor_calls;
}
#endif

int main()
{
    int failures=0;
#define CHECK(c,m) do { if(!(c)) { puts("FAIL: " m); ++failures; } } while(0)
    std::ifstream file("test/bench_vec3.nut"); std::ostringstream text; text<<file.rdbuf();
    std::string definitions=text.str(); size_t marker=definitions.find("// The observer loads");
    if(marker==std::string::npos) { puts("FAIL: benchmark definitions missing"); return 1; }
    definitions.resize(marker);
    const char *names[]={"arrays_operators","arrays_methods","reuse_methods"};
    const SQInteger counts[]={120,1,0,2,3,11,119,1000,4000,-1};
    std::vector<SQFloat> expected;
    std::vector<SQFloat> scalar_results;
    for(int enabled=0;enabled<2;++enabled) {
        SQVM *v=sq_open(1024); SQJitContext &ctx=sqjit_context(v->_sharedstate);
        ctx.enabled=enabled!=0; ctx.threshold=1; ctx.trace=ctx.trace_stats=false; sqjit_observe_enable(v);
        sq_pushroottable(v); sqstd_register_mathlib(v); sq_pop(v,1);
#if SQJIT_HAS_EXTERNAL_NATIVE
        // Invoke the generated entry directly. The interpreter must never
        // hide a failed guard or a partially published result here.
        if(enabled) {
            sq_pushroottable(v); sqstd_register_stringlib(v); sq_pop(v,1);
            CHECK(run(v,R"sq(
                class ArenaCell {
                    value = 0
                    constructor(v) { this.value = v }
                    function fetch(items, k) { return this.value + items[k].value }
                    function publish(items, k) { items[k] = this }
                    function subtotal(width) {
                        local sum = this.value, prev = ArenaCell(3)
                        for (local k=0; k<width; ++k) {
                            local next = ArenaCell(k)
                            sum += prev.value
                            prev = next
                        }
                        return sum + prev.value
                    }
                }
                // Lock the class before compiling the root directly.
                ArenaCell(0)
                function private_record(n, key) {
                    local row = { value = n, prev = null }, alias = row
                    if (key != 0) alias.opt <- 11
                    if ("prev" in row) row.value = row.value + 1
                    if (key == 2) alias.missing = 3
                    if (key == 3) return ("missing" in row) ? 1 : 0
                    return row.opt + alias.value
                }
                function record_chain(n, depth) {
                    local head = null
                    for (local i=0; i<n; ++i) {
                        head = { value = i, prev = head }
                    }
                    for (local i=0; i<depth; ++i) head = head.prev
                    return head.value
                }
                function record_buffers(n, key) {
                    local row = { held = [42], label = "zero" }
                    for (local i=0; i<n; ++i) {
                        local buf = [i + 7]
                        if (i == 0) row.held = buf
                        if (i == key) row.label = key == 0 ? "" : "phase"
                    }
                    return row.held[0] * 10 + row.label.len()
                }
                function short_select(n, divisor) {
                    local sum = 0
                    for (local i=0; i<n; ++i) {
                        local accept = (i < 2 || 42 / divisor >= i) && i != 1
                        if (accept) sum += i + 1
                    }
                    return sum
                }
                function private_cells(n, key) {
                    local held = ArenaCell(17), cells = [held]
                    for (local i=0; i<n; ++i) cells[0] = ArenaCell(i+9)
                    return held.fetch(cells, key)
                }
                function published_cells(n, key) {
                    local first = ArenaCell(17), items = [first, first]
                    for (local i=0; i<n; ++i) {
                        local current = ArenaCell(i+9)
                        current.publish(items, i & 1)
                    }
                    return items[key].value * 3 + items[1-key].value
                }
                function scratch_cells(n, width) {
                    local origin = ArenaCell(7), sum = 0
                    for (local i=0; i<n; ++i) sum += origin.subtotal(width)
                    return sum + origin.value
                }
                function make_counter(seed) {
                    local x = seed
                    return function(step) { x += step; return x }
                }
                function advance(step, fn) { return fn(step) + 1 }
                function private_counters(n, divisor) {
                    local a = make_counter(2), b = make_counter(7)
                    local sum = 0
                    for (local i=0; i<n; ++i) {
                        local next = (i & 1) == 0 ? a : b
                        sum += advance(3, next)
                    }
                    return sum / divisor
                }
                function private_buffer(n, key) {
                    local data = array(1, 11), view = data
                    for (local i=0; i<n; ++i) data.append(i+7)
                    view[0] += data.len()
                    local last = view.pop()
                    return data[key] + last*3
                }
                function private_rows(n, k) {
                    local rows = array(n, null)
                    for (local i=0; i<n; ++i) rows[i] = [i, i+3]
                    return rows[k][1]
                }
                function table_rows(n, key) {
                    local rows = {}, alias = rows
                    for (local i=0; i<n; ++i) {
                        local row = [i]
                        alias[i-5] <- row
                        for (local j=1; j<=32; ++j) row.append(i+j)
                    }
                    return rows[key][0]*100 + alias[key][32]
                }
                function table_chain(n, key) {
                    local rows = []
                    for (local i=0; i<n; ++i) {
                        local row = {}
                        row[i-3] <- i*7
                        rows.append(row)
                    }
                    return rows[key][key-3]
                }
                function table_changes(n, key) {
                    local t = {}, alias = t
                    for (local i=0; i<n; ++i) t[i-11] <- i
                    for (local j=0; j<n; j+=2) {
                        local old = delete alias[j-11]
                        if ((j-11) in t) return -77
                        t[j-11] <- old + 100
                    }
                    alias[key] = t[key] + 5
                    return t[key]
                }
                function table_size(n, key) {
                    local t = { first = n }
                    local field = key == 0 ? "first" : "second"
                    t[field] <- n+1
                    if (key == 2) t.len <- 8
                    return t.len()*100 + t.first
                }
                function text_search(n, key) {
                    local sources = ["AbA\0ba"]
                    local text = sources[0].slice(0, n)
                    local pos = text.find("b", key)
                    if (pos == null) return -7
                    return (pos+1)*10 + text.len()
                }
                function text_missing(n, key) {
                    local sources = ["ab"]
                    return sources[0].find("a", key) + n
                }
                function text_keys(n, key) {
                    local counts = {}
                    for (local i=0; i<n; ++i) {
                        local label = "id:" + (i%97).tostring()
                        if (label in counts) counts[label] = counts[label] + 1
                        else counts[label] <- 1
                    }
                    local field = "id:" + key.tostring()
                    local result = delete counts[field]
                    return counts.len()*10000 + result
                }
                function text_slots(n, key) {
                    local names = ["_a\0x", "_a\0y", "_len"]
                    local t = {}
                    t[names[0].slice(1)] <- n
                    t[names[1].slice(1)] <- n+1
                    if (key == 2) t[names[2].slice(1)] <- n
                    return t.len()*100 + t[names[key].slice(1)]
                }
                function text_parts(n, key) {
                    local rows = ["AX/by/C"]
                    local parts = split(rows[0], "/")
                    local text = parts.join("-").tolower().toupper(0, n)
                    return parts.len()*1000 + text[key]
                }
                function join_fields(n, key) {
                    local rows = ["", "ab", "", "xy", ""]
                    local seps = ["", "/", "::"]
                    local line = rows.join(seps[n])
                    return line.len()*1000 + line[key]
                }
                function text_hold(n, key) {
                    local rows = []
                    for (local i=0; i<n; ++i) rows.append("r"+i.tostring())
                    local label = "r" + key.tostring()
                    if (rows[key] != label) return -1
                    return rows.join("|").len()
                }
                function descend_left(state, depth, index) {
                    state[0] = state[0] + 1
                    if (depth <= 0) return state[index]
                    local before = state[0]
                    return before + descend_right(state, depth-1, index)
                }
                function descend_right(state, depth, index) {
                    state[0] = state[0] + 2
                    if (depth <= 0) return state[index]
                    local before = state[0]
                    return before - descend_left(state, depth-1, index)
                }
                function descend_start(state, depth, index) {
                    return depth + descend_left(state, depth, index)
                }
                function private_descent(n, key) {
                    local state = [0, 20], alias = state
                    local value = descend_start(state, n, key)
                    return alias[0]*100 + value
                }
                function split_count(n, weight) {
                    if (n <= 0) return weight
                    return split_count(n-1, weight+1) + split_count(n-1, weight-1)
                }
                function tail_steps(n, value) {
                    if (n <= 0) return value
                    return tail_steps(n-1, value+2)
                }
                function weighted_depth(depth, seed) {
                    if (depth <= 0) return seed
                    local part = seed + depth * 0.5
                    return part + weighted_depth(depth-1, seed + 0.5)
                }
                function depth_score(n, key) {
                    return (weighted_depth(n, key * 0.5) * 2.0).tointeger()
                }
                function private_stages(n, key) {
                    local make = function(bias) {
                        local state = bias
                        return function(x) { state = state + x; return state + bias }
                    }
                    local stages = [make(1), make(3)]
                    local total = 0
                    for (local i=0; i<n; ++i) {
                        if (i == 1) stages[key] = make(5)
                        local v = i
                        foreach (stage in stages) v = stage(v)
                        total += v
                    }
                    return total
                }
                function private_fold(n, key) {
                    local values = [n, n, n]
                    local keep = function(i,x) { return i < x }
                    local twice = function(x) { x = x + 2; return x * 2 }
                    local append = function(a,b) { return a * 10 + b }
                    local filtered = values.filter(keep)
                    local mapped = filtered.map(twice)
                    local s = mapped.reduce(append,1)
                    return s + values[0] + key
                }
                function private_bytes(choice, index) {
                    local values = ["", "a", "ab\x00c", "old", "\xc3\x96", "longer", "x", "bb"]
                    local alias = values
                    alias[3] = (choice & 1) ? "\xff" : "zz"
                    local text = values[choice & 7]
                    return text[index] + text.len()*513
                }
                function record_label(choice, index) {
                    local name = "code", row = {}
                    row[name] <- name
                    if (choice) row[name] = "ok"
                    if (name in row) return row[name][index] + name.len()*1000
                    return -1
                }
                function repeated_arrays(n, k) {
                    local sum = 0
                    for (local i=0; i<n; ++i) {
                        local tmp = [i, i+1]
                        sum += tmp[k]
                    }
                    return sum
                }
            )sq"),"private arena definitions");
            CHECK(run(v,R"sq(
                class WeightedReading {
                    level = 0.0
                    constructor(value) { this.level = value }
                    function _mul(factor) { return WeightedReading(this.level * factor) }
                }
                class Calibrator {
                    sum = 0.0
                    function feed(reading, scale = 0.5) {
                        local weighted = reading * scale
                        local magnitude = sqrt(weighted.level * weighted.level)
                        this.sum += magnitude * (magnitude > 1.0 ? 0.5 : 2.0)
                        return this.sum
                    }
                }
                function calibrated(n) {
                    local meter = Calibrator(), total = 0.0
                    for (local i=0; i<n; ++i) {
                        local r = WeightedReading((i & 7) - 3.0)
                        total += meter.feed(r)
                        total += meter.feed(r, 0.25)
                    }
                    return total
                }
                function measure_power(x, y) { return pow(x.tofloat(), 2.0) + sqrt(y * y) }
                function power_series(n) {
                    local total = 0.0
                    for (local i=0; i<n; ++i) total += measure_power(i & 7, i - 3.0)
                    return total
                }
                function squared(x) { return pow(x.tofloat(), 2.0) }
                function mixed_readings(n, key) {
                    local data=array(n,null), alias=data
                    alias[0]=9007199254740993
                    data[1]=0.25
                    data[2]=9007199254740992
                    alias[3]=2
                    local x=(alias[4]=data[key])
                    local y=data[3]
                    if (key==0) y=alias[2]
                    return ((data[4]-y)*2 + 1)*0.5 + x*0.0
                }
                function wide_power(n) {
                    // Ten loop-carried doubles span a libm call. Only eight
                    // can live in callee-saved floating-point registers.
                    local a=1.0, b=2.0, c=3.0, d=4.0, e=5.0
                    local f=6.0, g=7.0, h=8.0, q=9.0, z=10.0
                    for (local i=0; i<n; ++i) {
                        a+=squared(i+1)
                        b+=a; c+=b; d+=c; e+=d; f+=e; g+=f; h+=g; q+=h
                        z+=q + 9/(i-5)
                    }
                    return z
                }
                for (local k=0; k<4; ++k) {
                    if (calibrated(10) != 211.5 || power_series(10) != 168.0 || wide_power(3) != 813.0)
                        throw "numeric method warmup"
                }
            )sq"),"overloaded operators, method defaults and numeric helpers");
            SQJitExecutionScope execution(ctx,v);
            if(auto *fn=closure(v,"mixed_readings")) {
                SQObjectPtr frame[MAX_FUNC_STACKSIZE];
                frame[0]=v->_roottable; frame[1]=SQInteger(5); frame[2]=SQInteger(0);
                SQJitNative code;
                const auto compiled=sqjit_backend_compile_proto(fn->_function,frame,fn,&code,true);
                CHECK(compiled && code._code && code._stack_storage_slots==3 && !code._requires_vm_frame,
                      "mixed arrays compile with private payloads and tags");
                if(compiled && code._code && !code._requires_vm_frame) {
                    auto entry=(SQJitNativeObjectFn)code._code.Entry();
                    auto probe=[&](SQInteger n,SQInteger key,bool hit,SQFloat expected=0.0) {
                        frame[1]=n; frame[2]=key;
                        SQObjectPtr out(SQInteger(-123));
                        CHECK(entry(frame,&out,fn)==(hit ? SQ_JIT_NATIVE_RETURNED : SQ_JIT_NATIVE_GUARD_FAILED),
                              "mixed array checks bounds and null operands");
                        CHECK(hit ? (sq_type(out)==OT_FLOAT && _float(out)==expected) :
                                    (sq_type(out)==OT_INTEGER && _integer(out)==-123),
                              "mixed arithmetic preserves integers until conversion and publishes on success");
                    };
                    probe(5,0,true,1.5); // Subtract above 2^53 before converting.
                    probe(4096,1,true,-1.25);
                    probe(6,5,false); // Null operand after successful stores.
                    probe(5,5,false);
                    probe(5,-1,false);
                    probe(4,0,false); // Destination is out of bounds.
                    probe(-1,0,false);
                    probe((1<<19)+1,1,false);
                    probe(5,3,true,0.5);
                }
            } else CHECK(false,"find mixed array entry");
            for(const char *name : {"calibrated", "power_series", "wide_power"}) {
                SQClosure *fn = closure(v,name);
                SQJitNative *native = fn && fn->_function->_jit ? fn->_function->_jit->_entry : nullptr;
                const bool objects = std::string(name) == "calibrated";
                CHECK(native && native->_code.Entry() && native->_stack_storage_slots==2,
                      "numeric plan uses only the two original parameters");
                if(!native || !native->_code.Entry()) continue;
                if(objects) CHECK(native->_object_plan && native->_object_plan->allocations_removed==4 &&
                                  native->_object_plan->calls_inlined>=9,"operator results are virtual");
                SQObjectPtr frame[MAX_FUNC_STACKSIZE];
                frame[0]=v->_roottable;
                frame[2]=SQObjectPtr(SQArray::Create(v->_sharedstate,1));
                auto *sentinel = _array(frame[2]);
                auto probe = [&](SQInteger n, bool hit, SQFloat expected=0.0) {
                    frame[1]=n;
                    SQObjectPtr out(SQInteger(-123));
                    auto entry = (SQJitNativeObjectFn)native->_code.Entry();
                    auto status = entry(frame,&out,fn);
                    CHECK(status==(hit ? SQ_JIT_NATIVE_RETURNED : SQ_JIT_NATIVE_GUARD_FAILED),
                          "numeric entry checks its dependencies");
                    CHECK(hit ? (sq_type(out)==OT_FLOAT && _float(out)==expected) :
                                (sq_type(out)==OT_INTEGER && _integer(out)==-123),
                          "numeric entry publishes only a successful result");
                    CHECK(sq_type(frame[2])==OT_ARRAY && _array(frame[2])==sentinel,
                          "inlined math preserves the caller's adjacent slot");
                };
                if(std::string(name) == "wide_power") {
                    probe(0,true,10.0);
                    probe(3,true,813.0);
                    // Division by zero after several calls must discard the
                    // partial result and leave the entry usable on retry.
                    probe(6,false);
                    probe(2,true,231.0);
                    continue;
                }
                probe(0,true);
                probe(2,true,objects ? 12.5 : 6.0);
                probe(4099,true,objects ? 34654233.5 : 8458251.0);
                auto *root = _table(v->_roottable);
                auto replace = [&](SQTable *table, const char *key) {
                    SQObjectPtr field=SQString::Create(v->_sharedstate,key), saved;
                    CHECK(table->Get(field,saved) && table->Set(field,SQObjectPtr(fn)),
                          "replace a lowered call target");
                    probe(2,false);
                    CHECK(table->Set(field,saved),"restore a lowered call target");
                    probe(2,true,objects ? 12.5 : 6.0);
                };
                replace(root,"sqrt");
                if(objects) {
                    SQObjectPtr cls;
                    if(root->Get(SQString::Create(v->_sharedstate,"WeightedReading"),cls) && sq_type(cls)==OT_CLASS) {
                        auto &multiply = _class(cls)->_metamethods[MT_MUL];
                        SQObjectPtr saved = multiply;
                        multiply = SQObjectPtr(fn);
                        probe(2,false);
                        multiply = saved;
                        probe(2,true,12.5);
                    } else CHECK(false,"find operator owner");
                } else {
                    replace(root,"pow");
                    replace(root,"measure_power");
                    replace(_table(v->_sharedstate->_number_default_delegate),"tofloat");
                }
            }
            for(const char *name : {"private_buffer","private_rows","private_cells","published_cells",
                                    "scratch_cells","repeated_arrays","private_counters","private_record",
                                    "record_chain","record_buffers","short_select","private_bytes","record_label",
                                    "private_descent","split_count","depth_score","tail_steps",
                                    "private_stages","private_fold","table_rows","table_chain",
                                    "table_changes","table_size","text_search","text_missing",
                                    "text_keys","text_slots","text_parts","join_fields","text_hold"}) {
                auto *fn = closure(v,name);
                if(!fn) { CHECK(false,"private arena closure"); continue; }
                SQObjectPtr frame[MAX_FUNC_STACKSIZE];
                frame[0]=v->_roottable; frame[1]=SQInteger(9); frame[2]=SQInteger(0);
                SQJitNative code;
                auto result=sqjit_backend_compile_proto(fn->_function,frame,fn,&code,true);
                CHECK(result && code._code && !code._requires_vm_frame && code._stack_storage_slots==3,
                      "private arena compiles with only its arguments on the VM stack");
                if(!result || !code._code || code._requires_vm_frame) continue;
                auto entry=(SQJitNativeObjectFn)code._code.Entry();
                auto probe=[&](SQInteger n,SQInteger key,bool success,SQInteger expected=0) {
                    frame[1]=n; frame[2]=key;
                    SQObjectPtr out(SQInteger(-123));
                    CHECK(entry(frame,&out,fn)==(success?SQ_JIT_NATIVE_RETURNED:SQ_JIT_NATIVE_GUARD_FAILED),
                          "private operation returns the expected status");
                    CHECK(sq_type(out)==OT_INTEGER && _integer(out)==(success?expected:-123),
                          "private writes publish only the successful scalar result");
                    CHECK(sq_type(frame[1])==OT_INTEGER && _integer(frame[1])==n &&
                          sq_type(frame[2])==OT_INTEGER && _integer(frame[2])==key &&
                          sq_type(frame[3])==OT_NULL,"guard and success preserve caller slots");
                };
                if(std::string(name)=="private_descent") {
                    probe(0,0,true,101);
                    probe(1,1,true,322);
                    probe(2,0,true,402);
                    probe(5,2,false); // Fail inside a callee after private writes.
                    probe(4096,0,false); // Exhaust the private frame area.
                    probe(1,0,true,305);
                    auto *root = _table(v->_roottable);
                    SQObjectPtr field=SQString::Create(v->_sharedstate,"descend_right"), saved;
                    CHECK(root->Get(field,saved) && root->Set(field,SQObjectPtr(fn)),
                          "replace an indirect recursive target");
                    probe(1,0,false);
                    CHECK(root->Set(field,saved),"restore recursive target");
                    probe(1,0,true,305);
                } else if(std::string(name)=="split_count") {
                    for(int n=0; n<=9; ++n) probe(n,-7,true,-7*(1<<n));
                    probe(4096,1,false);
                    probe(5,3,true,96);
                } else if(std::string(name)=="tail_steps") {
                    probe(0,8,true,8);
                    probe(50000,-3,true,99997); // Reuse a single private call frame.
                } else if(std::string(name)=="depth_score") {
                    for(int n=0; n<=12; ++n) probe(n,7,true,(n+1)*(n+7));
                    probe(4096,3,false);
                    probe(3,-9,true,-24);
                } else if(std::string(name)=="private_stages") {
                    probe(1,2,true,8); // No replacement yet.
                    probe(2,2,false);
                    probe(3,-1,false);
                    for(int k=0; k<=1; ++k) {
                        SQInteger bias[2]={1,3}, state[2]={1,3}, total=0;
                        for(int i=0; i<20; ++i) {
                            if(i==1) bias[k]=state[k]=5;
                            SQInteger value=i;
                            for(int j=0; j<2; ++j) {
                                state[j]+=value;
                                value=state[j]+bias[j];
                            }
                            total+=value;
                            probe(i+1,k,true,total);
                        }
                    }
                } else if(std::string(name)=="private_fold") {
                    probe(0,5,true,6); // No elements pass, retain the seed.
                    probe(2,1,true,191);
                    auto *delegate = _table(v->_sharedstate->_array_default_delegate);
                    for(const char *method : {"filter", "map", "reduce"}) {
                        SQObjectPtr field=SQString::Create(v->_sharedstate,method), saved;
                        CHECK(delegate->Get(field,saved) && delegate->Set(field,SQObjectPtr(fn)),
                              "replace fused array method");
                        probe(3,0,false);
                        CHECK(delegate->Set(field,saved),"restore fused array method");
                        if(sq_type(saved)==OT_NATIVECLOSURE) {
                            auto *native=_nativeclosure(saved);
                            const auto arity=native->_nparamscheck;
                            native->_nparamscheck=0;
                            probe(3,0,false);
                            native->_nparamscheck=arity;
                        }
                        probe(3,0,true,2113);
                    }
                } else if(std::string(name)=="private_bytes") {
                    const std::string strings[]={"", "a", std::string("ab\0c",4), "\xff",
                                                 "\xc3\x96", "longer", "x", "bb"};
                    for(SQInteger n=0; n<8; ++n) {
                        const auto &text = strings[n];
                        const auto size = (SQInteger)text.size();
                        for(SQInteger key=-2; key<=size+1; ++key) {
                            bool hit = key>=0 && key<size;
                            probe(n,key,hit,hit ? size*513+(unsigned char)text[key] : 0);
                        }
                    }
                    probe(3,0,true,768); // Valid after repeated bounds failures.
                } else if(std::string(name)=="record_label") {
                    // A field key can itself be the stored value and remain live.
                    probe(0,3,true,4101);
                    probe(1,1,true,4107);
                    probe(1,2,false);
                    probe(0,0,true,4099);
                } else if(std::string(name)=="private_record") {
                    probe(7,1,true,19);
                    probe(7,0,false); // A former occupant of this address had opt.
                    probe(7,2,false); // SET cannot create a missing field.
                    probe(7,3,true,0);
                    probe(-12,1,true,0);
                } else if(std::string(name)=="record_chain") {
                    probe(0,0,false);
                    probe(1,0,true,0);
                    probe(12000,0,true,11999);
                    probe(12000,11999,true,0); // Follow aliases across several blocks.
                    probe(12000,12000,false);
                    probe(12000,12001,false);
                    probe(2,1,true,0);
                } else if(std::string(name)=="record_buffers") {
                    probe(0,0,true,424);
                    probe(7,0,true,70); // The first buffer survives later allocations.
                    probe(7,2,true,75);
                    probe(7,9,true,74);
                    probe(257,1,true,75); // A record holds an alias across several pages.
                    auto *delegate = _table(v->_sharedstate->_string_default_delegate);
                    SQObjectPtr field = SQString::Create(v->_sharedstate,"len"), saved;
                    CHECK(delegate->Get(field,saved) && delegate->Set(field,SQObjectPtr(fn)),
                          "replace string length");
                    probe(7,2,false);
                    CHECK(delegate->Set(field,saved),"restore string length");
                    if(sq_type(saved)==OT_NATIVECLOSURE) {
                        auto *len = _nativeclosure(saved);
                        const SQInteger arity = len->_nparamscheck;
                        len->_nparamscheck = 2;
                        probe(7,2,false);
                        len->_nparamscheck = arity;
                    }
                    probe(7,2,true,75);
                } else if(std::string(name)=="short_select") {
                    CHECK(sqjit_a64_arena_candidate(fn->_function,frame),
                          "short-circuit comparisons promote after a hot loop");
                    probe(0,0,true,0);
                    probe(2,0,true,1); // A skipped divide must not trigger a guard.
                    probe(3,0,false);
                    probe(6,14,true,8);
                    probe(6,-2,true,1);
                } else if(std::string(name)=="private_buffer") {
                    probe(129,0,true,11+130+135*3);
                    probe(129,128,true,134+135*3);
                    probe(129,129,false);
                    probe(4,-1,false);
                    probe(0,0,false);
                    frame[0] = SQTable::Create(v->_sharedstate, 0);
                    probe(9,0,false);
                    frame[0] = v->_roottable;
                    SQObjectPtr out(SQInteger(-123));
                    frame[1] = SQFloat(9.0);
                    CHECK(entry(frame,&out,fn)==SQ_JIT_NATIVE_GUARD_FAILED && _integer(out)==-123,
                          "changed argument type rejects without publishing");
                    for(const char *key : {"append","len","pop","array"}) {
                        auto *table=!strcmp(key,"array") ? _table(v->_roottable) :
                            _table(v->_sharedstate->_array_default_delegate);
                        SQObjectPtr field=SQString::Create(v->_sharedstate,key), saved;
                        CHECK(table->Get(field,saved) && table->Set(field,SQObjectPtr(fn)),
                              "replace array binding");
                        probe(9,0,false);
                        CHECK(table->Set(field,saved),"restore array binding");
                        if(!strcmp(key,"pop") && sq_type(saved)==OT_NATIVECLOSURE) {
                            auto *pop = _nativeclosure(saved);
                            const SQInteger arity = pop->_nparamscheck;
                            pop->_nparamscheck = 2;
                            probe(9,0,false);
                            pop->_nparamscheck = arity;
                        }
                        probe(9,0,true,21+15*3);
                    }
                } else if(std::string(name)=="private_counters") {
                    // The inlined helper and both factory results have separate
                    // identities. Discard all captured writes on a late guard.
                    probe(0,1,true,0);
                    probe(3,1,true,26);
                    probe(4000,0,false);
                    probe(3,2,true,13);
                    auto *root = _table(v->_roottable);
                    for(const char *name : {"advance","make_counter"}) {
                        SQObjectPtr key=SQString::Create(v->_sharedstate,name), saved;
                        CHECK(root->Get(key,saved) && sq_type(saved)==OT_CLOSURE,"find scalar binding");
                        CHECK(root->Set(key,SQObjectPtr(fn)),"replace scalar binding");
                        probe(3,1,false);
                        CHECK(root->Set(key,saved),"restore scalar binding");
                        probe(3,1,true,26);
                    }
                    SQObjectPtr key=SQString::Create(v->_sharedstate,"make_counter"), old;
                    CHECK(root->Get(key,old) && sq_type(old)==OT_CLOSURE,"find captured factory");
                    if(sq_type(old)!=OT_CLOSURE) continue;
                    SQObjectPtr weak(_closure(old)->GetWeakRef(OT_CLOSURE));
                    SQObjectPtr replacement(_closure(old)->Clone());
                    CHECK(root->Set(key,replacement),"replace factory with a clone");
                    old.Null();
                    v->temp_reg.Null();
                    CHECK(sq_type(_weakref(weak)->_obj)==OT_NULL,"scalar code holds only a weak witness");
                    probe(3,1,false);
                } else if(std::string(name)=="published_cells") {
                    // A nested method publishes alternating references. Both
                    // slots must keep their own instance across backedges.
                    probe(0,1,true,68);
                    probe(1,0,true,44);
                    probe(12000,0,true,12007*3+12008);
                    probe(12000,1,true,12008*3+12007);
                    probe(12000,2,false);
                } else if(std::string(name)=="scratch_cells") {
                    probe(0,600,true,7);
                    probe(2,0,true,27);
                    // One iteration crosses the inline boundary. Together the
                    // objects would exceed 64 MiB without a safe loop rewind.
                    probe(7400,600,true,7 + 7400LL * (10 + 599 * 600 / 2));
                } else if(std::string(name)=="private_cells") {
                    probe(0,0,true,34);
                    probe(12000,0,true,12025);
                    probe(12000,1,false); // Discard private writes after several block allocations.
                    SQObjectPtr key=SQString::Create(v->_sharedstate,"ArenaCell"), saved;
                    auto *root = _table(v->_roottable);
                    CHECK(root->Get(key,saved) && sq_type(saved)==OT_CLASS,"find arena class");
                    if(sq_type(saved)!=OT_CLASS) continue;
                    CHECK(root->Set(key,SQObjectPtr(fn)),"replace arena class");
                    probe(3,0,false);
                    CHECK(root->Set(key,saved),"restore arena class");
                    auto *cls = _class(saved);
                    SQObjectPtr methodKey = SQString::Create(v->_sharedstate,"fetch");
                    auto *slot = cls->_members->GetRawSlot(methodKey);
                    CHECK(slot && _ismethod(*slot),"find arena method");
                    if(!slot || !_ismethod(*slot)) continue;
                    auto &method = cls->_methods[_member_idx(*slot)].val;
                    SQObjectPtr original = method;
                    method = SQObjectPtr(fn);
                    probe(3,0,false);
                    method = original;
                    probe(3,0,true,28);
                } else if(std::string(name)=="text_search") {
                    probe(6,0,true,26);
                    probe(6,2,true,-7); // find stops at the embedded NUL.
                    probe(6,4,true,56); // A search can also start after it.
                    probe(-1,4,true,55);
                    probe(0,0,true,-7);
                    probe(6,-1,true,-7);
                    probe(7,0,false);
                    probe(-7,0,false);
                    auto *delegate = _table(v->_sharedstate->_string_default_delegate);
                    for(const char *name : {"slice","find"}) {
                        SQObjectPtr key = SQString::Create(v->_sharedstate,name), saved;
                        CHECK(delegate->Get(key,saved) && delegate->Set(key,SQObjectPtr(fn)),
                              "replace text method");
                        probe(6,0,false);
                        CHECK(delegate->Set(key,saved),"restore text method");
                        probe(6,0,true,26);
                    }
                } else if(std::string(name)=="text_missing") {
                    probe(3,0,true,3); // Offset zero is a successful search.
                    probe(3,1,false);  // Null cannot be consumed by addition.
                    probe(3,2,false);
                    probe(-5,0,true,-5);
                } else if(std::string(name)=="text_keys") {
                    probe(0,0,false);
                    probe(1,0,true,1);
                    probe(97,97,false);
                    for(int key : {0,1,71,96})
                        probe(100003,key,true,960000+(100002-key)/97+1);
                } else if(std::string(name)=="text_slots") {
                    probe(7,0,true,207);
                    probe(7,1,true,208);
                    probe(7,2,false); // A slice shadows the default length method.
                    probe(8,0,true,208);
                } else if(std::string(name)=="text_parts") {
                    probe(0,0,true,3000+'a');
                    probe(2,1,true,3000+'X');
                    probe(2,3,true,3000+'b');
                    probe(7,6,true,3000+'C');
                    probe(8,0,false);
                    probe(1,7,false);
                    probe(1,2,true,3000+'-');
                } else if(std::string(name)=="join_fields") {
                    probe(0,2,true,4000+'x');
                    probe(1,0,true,8000+'/');
                    probe(1,3,true,8000+'/');
                    probe(1,4,true,8000+'/');
                    probe(1,7,true,8000+'/');
                    probe(2,9,true,12000+'y');
                    probe(2,12,false);
                } else if(std::string(name)=="text_hold") {
                    probe(0,0,false);
                    probe(1,0,true,2);
                    probe(4099,0,true,23483); // Borrowed bytes survive multiple pages.
                    probe(4099,4098,true,23483);
                    probe(4099,4099,false);
                } else if(std::string(name)=="table_rows") {
                    for(int n : {1,31,32,95,96,257}) {
                        probe(n,-5,true,32);
                        probe(n,n-6,true,(n-1)*101+32);
                        probe(n,n-5,false);
                    }
                    probe(257,0,true,537);
                } else if(std::string(name)=="table_chain") {
                    for(int n : {7,8,9,129,1025}) {
                        probe(n,0,true,0);
                        probe(n,n-1,true,7*(n-1));
                        probe(n,n,false);
                    }
                } else if(std::string(name)=="table_changes") {
                    probe(0,0,false);
                    for(int n : {1,24,25,1024}) {
                        for(int i : {0,1,11,n-1,n})
                            probe(n,i-11,i<n,i+5+(i%2 ? 0 : 100));
                    }
                    probe(1,-11,true,105);
                } else if(std::string(name)=="table_size") {
                    probe(7,0,true,108);
                    probe(7,1,true,207);
                    probe(7,2,false); // An own slot shadows the default method.
                    auto *delegate = _table(v->_sharedstate->_table_default_delegate);
                    SQObjectPtr field = SQString::Create(v->_sharedstate,"len"), saved;
                    CHECK(delegate->Get(field,saved) && delegate->Set(field,SQObjectPtr(fn)),
                          "replace table length");
                    probe(7,0,false);
                    CHECK(delegate->Set(field,saved),"restore table length");
                    if(sq_type(saved)==OT_NATIVECLOSURE) {
                        auto *len = _nativeclosure(saved);
                        const SQInteger arity = len->_nparamscheck;
                        len->_nparamscheck = 2;
                        probe(7,1,false);
                        len->_nparamscheck = arity;
                    }
                    probe(7,1,true,207);
                } else if(std::string(name)=="private_rows") {
                    probe(24,3,true,6);
                    probe(24,23,true,26);
                    probe(24,24,false);
                    probe(40,0,true,3);
                    probe(4099,4098,true,4101);
                    probe(4099,4099,false);
                    probe(1<<18,0,false); // Exhaust the descriptor budget.
                    probe(-1,0,false);
                    probe(1,0,true,3);
                } else {
                    probe(4099,1,true,4099*4100/2);
                    probe(4099,2,false);
                    probe(0,2,true,0);
                }
            }
        }
#endif
        CHECK(run(v,definitions.c_str()),"load real Vec3 kernels");
        size_t sample=0;
        for(const char *name:names) {
            for(SQInteger n:counts) {
                SQFloat value=0;
                CHECK(call(v,name,n,value),"Vec3 call succeeds");
                if(!enabled) expected.push_back(value);
                else CHECK(std::isfinite(value) && std::fabs(value-expected[sample])<1e-12,"original Vec3 agrees with interpreter");
                ++sample;
            }
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
            if(enabled) {
                SQJitObjectPlan *p=plan(v,name);
                CHECK(p && p->allocations_removed>0 && p->calls_inlined>0,"original object program is scalar-replaced");
                CHECK(observe(v,name).frame.successes>0,"scalar-replaced frame executes");
                // Invoke the artifact without VM rescue; virtual object slots
                // must remain untouched, proving this is real elimination.
                if(p) {
                    printf("scalarized %s: %lld instructions, %lld slots, %lld allocations, %lld calls\n",name,
                        (long long)p->Lowered()->_ninstructions,(long long)p->Lowered()->_stacksize,
                        (long long)p->allocations_removed,(long long)p->calls_inlined);
                    SQObjectPtr stack[MAX_FUNC_STACKSIZE],out;
                    sq_pushroottable(v); HSQOBJECT root; sq_getstackobj(v,-1,&root); stack[0]=root; sq_pop(v,1);
                    stack[1]=SQObjectPtr((SQInteger)120);
                    SQInteger status=sqjit_object_plan_entry(stack,&out,closure(v,name));
                    CHECK(status==SQ_JIT_NATIVE_RETURNED && sq_type(out)==OT_FLOAT &&
                        std::fabs(_float(out)-0.021712587807413163)<1e-12,"direct scalar artifact checksum");
                    for(SQInteger n=2;n<MAX_FUNC_STACKSIZE;++n) CHECK(sq_type(stack[n])==OT_NULL,"no virtual object reaches VM stack");
                    // Synthetic registers must not alias a caller's live VM
                    // cells. Null-filled storage alone would hide accidental
                    // clears of those cells during scalarized execution.
                    SQObjectPtr sentinel(SQArray::Create(v->_sharedstate,1));
                    _array(sentinel)->_values[0]=(SQInteger)73;
                    for(SQInteger n=2;n<MAX_FUNC_STACKSIZE;++n) stack[n]=sentinel;
                    out.Null();
                    status=sqjit_object_plan_entry(stack,&out,closure(v,name));
                    CHECK(status==SQ_JIT_NATIVE_RETURNED && sq_type(out)==OT_FLOAT &&
                        std::fabs(_float(out)-0.021712587807413163)<1e-12,"scalar artifact accepts populated caller storage");
                    for(SQInteger n=2;n<MAX_FUNC_STACKSIZE;++n)
                        CHECK(sq_type(stack[n])==OT_ARRAY && _array(stack[n])==_array(sentinel),
                            "synthetic registers preserve unrelated caller owners");
                    CHECK(_refcounted(sentinel)->_uiRef==MAX_FUNC_STACKSIZE-1,
                        "scalar replacement retains no hidden caller owner");
                }
            }
#endif
        }
        CHECK(run(v,"for(local i=0;i<3;i++) { if(fabs(arrays_operators(5.5)-arrays_operators(6))>1e-12) throw \"numeric parameter guard\"; }\n"
            "class ScalarBox { value=null; constructor(x=1.25){value=x} }\n"
            "function boxed(n) { local b=ScalarBox(n); return b.value*2 }\n"
            "function default_box(n) { local b=ScalarBox(); return b.value+n }\n"
            "function escaping(n) { local b=ScalarBox(n); return b }\n"
            "function aliases(n) { local a=Vec_arrays_operators(1.0,2.0,3.0),b=a; for(local i=0;i<n;i++){ b.set(0,a.get(0)+0.5) };return a.dot(b) }\n"
            "function changing_alias(n) { local a=Vec_arrays_operators(1.0,2.0,3.0),b=Vec_arrays_operators(2.0,3.0,4.0);for(local i=0;i<n;i++){b=a;b.set(0,a.get(0)+0.5)};return a.dot(b) }\n"
            "function rotating(n) {local a=Vec_arrays_operators(1.0,2.0,3.0),b=Vec_arrays_operators(4.0,5.0,6.0);for(local i=0;i<n;i++){local t=a;a=b;b=t;a.set(0,a.get(0)+n)};return a.dot(b)}\n"
            "function indexed(i) { local a=Vec_arrays_operators(1.25,2.5,3.75);a.set(i,7.5);return a.dot(a) }\n"
            "hits<-0;class EffectBox { value=null;constructor(x){hits=hits+1;value=x} }\n"
            "function effect(n) {local b=EffectBox(n);return b.value}\n"
            "class LateBox {value=null;constructor(){}}\n"
            "function late_field(n) {local b=LateBox();for(local i=0;i<n;i++){b.value=i};return b.value+1}\n"
            "for(local j=0;j<4;j++){\n"
            " if(boxed(4.25)!=8.5 || default_box(2)!=3.25 || escaping(7).value!=7 || aliases(4)!=22 || changing_alias(4)!=22) throw \"object values and aliases\";\n"
            " if(indexed(0)!=76.5625 || indexed(1)!=71.875 || indexed(2)!=64.0625) throw \"virtual dynamic store\";\n"
            " if(effect(j)!=j) throw \"constructor effects\";\n"
            " if(late_field(3)!=3) throw \"loop initializes field\";\n"
            " if(rotating(3)!=68 || rotating(4)!=136 || rotating(0)!=32) throw \"parallel object copies at backedge\";\n"
            "}\n"
            "local caught=false;try{late_field(0)}catch(e){caught=true};if(!caught) throw \"zero-trip null field\";\n"
            "if(indexed(1.9)!=71.875 || indexed(-0.5)!=76.5625) throw \"fractional array indices\";\n"
            "if(hits!=4) throw \"constructor effects replayed\";\n"
            "foreach(i in [-1,3,100]) { local caught=false;try{indexed(i)}catch(e){caught=true};if(!caught) throw \"virtual bounds exception\"; }\n"
        ),"aliases, default constructors, escapes, effects and bounds");
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
        if(enabled) {
#if SQJIT_HAS_X64_NATIVE
            CHECK(plan(v,"boxed") && plan(v,"default_box") && plan(v,"aliases") && plan(v,"indexed"),"generic record kernels scalarize");
            CHECK(plan(v,"rotating"),"loop object swaps scalarize");
#endif
            CHECK(!plan(v,"escaping") && !plan(v,"effect"),"observable escapes and effects are rejected");
#if SQJIT_HAS_X64_NATIVE
            CHECK(plan(v,"changing_alias"),"expanded plan retains both possible receivers");
            if(plan(v,"changing_alias")) {
                SQObjectPtr stack[MAX_FUNC_STACKSIZE],out;
                stack[0]=v->_roottable;
                for(SQInteger n:{0,1,4,0}) {
                    stack[1]=n;
                    SQFloat x=1.0+n*0.5;
                    CHECK(sqjit_object_plan_entry(stack,&out,closure(v,"changing_alias"))==SQ_JIT_NATIVE_RETURNED &&
                        sq_type(out)==OT_FLOAT && _float(out)==(n?x*x+13:20),
                        "tail method reads the selected alias even on zero trips");
                }
            }
#else
            CHECK(!plan(v,"changing_alias"),"fixed receiver plan rejects changing aliases");
#endif
            CHECK(!plan(v,"late_field"),"loop cannot change incoming field layout");
            CHECK(observe(v,"aliases").direct.successes>0,"inlined methods run on direct-call route");
            CHECK(observe(v,"indexed").direct.guard_failures>0,"virtual bounds guard falls back");
        }
#endif
        sq_collectgarbage(v);
        CHECK(run(v,"offset<-2; class RootReader {function read(n){typeof n;local total=0;for(local i=0;i<n;i++){total=total+offset};return total}}\n"
            "reader<-RootReader();reader_loop<-RootReader.read;\n"
            "for(local i=0;i<4;i++){if(reader.read(10)!=20) throw \"initial loop root\";}\n"
            "loop_root<-{offset=3};RootReader.read.setroot(loop_root);\n"
            "if(reader.read(10)!=30) throw \"changed loop root\";\n"
        ),"loop root identity and embedded weak-reference lifetime");
#if SQJIT_HAS_EXTERNAL_NATIVE
        if(enabled) CHECK(observe(v,"reader_loop").loop.successes>0 && observe(v,"reader_loop").loop.guard_failures>0,
            "loop root mutation actually guards native code");
#endif
        CHECK(run(v,"class GuardBox {value=1;constructor(x){value=x}function make(x){return GuardBox(x)}function read(){return value}}\n"
            "function factory(n){local a=GuardBox(n);local b=a.make(n+1);return b.read()}\n"
            "for(local i=0;i<3;i++){local warm=GuardBox(4);if(warm.make(4).read()!=4) throw \"warm object dependencies\";}\n"
            "for(local i=0;i<4;i++) {if(factory(4)!=5) throw \"initial factory\";}\n"
            "alternate_root<-{GuardBox=class {value=0;constructor(x){value=x+10}function read(){return value}}};\n"
            "GuardBox.make.setroot(alternate_root);\n"
            "if(factory(4)!=15) throw \"method root mutation\";\n"
            "GuardBox.make.setroot(getroottable());\n"
            "if(factory(4)!=5) throw \"method root restoration\";\n"
            "GuardBox._get<-function(key){if(key==\"GuardBox\") return function(x){return ::GuardBox(x+30)};throw key};\n"
            "if(factory(4)!=35) throw \"new lookup metamethod\";\n"
            "GuardBox.GuardBox<-function(x){return ::GuardBox(x+20)};\n"
            "if(factory(4)!=25) throw \"new member shadows root class\";\n"
            "if(boxed(4503599627370497)!=9007199254740994 || typeof boxed(4503599627370497)!=\"integer\") throw \"int64 object arithmetic\";\n"
        ),"root lookup guards and full-width numeric values");
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
        if(enabled) {
            const SQJitObservation o=observe(v,"factory");
            CHECK(plan(v,"factory") && o.direct.successes>0,
                "warming methods before their caller preserves allocation elimination");
            if(o.direct.guard_failures<3) {
                SQFunctionProto *p=closure(v,"factory")->_function;
                SQJitNative *native=p->_jit ? p->_jit->_entry : NULL;
                printf("factory invalidation: slots=%lld live=%lld plan=%d direct=%lld/%lld frame=%lld/%lld\n",
                    (long long)p->_stacksize, (long long)(native ? native->_stack_live_slots : -1),
                    native && native->_object_plan ? 1 : 0,
                    (long long)o.direct.successes, (long long)o.direct.guard_failures,
                    (long long)o.frame.successes, (long long)o.frame.guard_failures);
            }
            CHECK(o.direct.guard_failures>=3,
                "mutated lookup dependencies invalidate scalarized calls");
        }
#endif
        // An instance's default delegate is searched before root fallback.
        sq_getdefaultdelegate(v,OT_INSTANCE); sq_pushstring(v,"Vec_arrays_operators",-1);
        sq_pushroottable(v); sq_pushstring(v,"ScalarBox",-1); sq_get(v,-2); sq_remove(v,-2);
        CHECK(SQ_SUCCEEDED(sq_rawset(v,-3)),"replace instance default delegate lookup");
        sq_pop(v,1);
        CHECK(run(v,"local caught=false;try{arrays_operators(5)}catch(e){caught=true};if(!caught) throw \"default delegate shadow\";"),
            "new default delegate member precedes root class");
        sq_getdefaultdelegate(v,OT_INSTANCE); sq_pushstring(v,"Vec_arrays_operators",-1);
        sq_deleteslot(v,-2,SQFalse); sq_pop(v,1);
        CHECK(run(v,"if(fabs(arrays_operators(120)-0.021712587807413163)>1e-12 || boxed(4.25)!=8.5) throw \"code dependencies after GC\";\n"
            "ScalarBox.constructor<-function(x=1.25){value=x+2};\n"
            "if(boxed(4.25)!=12.5 || default_box(2)!=5.25) throw \"same-class constructor replacement\";\n"
            "ScalarBox<-class {value=null;constructor(x=2.0){value=x+1}};\n"
            "if(boxed(4.25)!=10.5 || default_box(2)!=5.0) throw \"class/constructor rebinding\";\n"
            "Vec_arrays_operators.dot<-function(o){return 4.5};\n"
            "if(fabs(arrays_operators(1000)-4.95)>1e-10) throw \"method rebinding\";\n"
        ),"class/method identity guards and dependency lifetime");
        sq_collectgarbage(v);
        CHECK(run(v,"if(boxed(5)!=12 || fabs(arrays_operators(1000)-4.95)>1e-10) throw \"collected dependencies\";"),"collected dependencies invalidate native assumptions");
        // The tag used internally for a local closure can also be an ordinary
        // Squirrel integer. Exercise both sides of the join and array indexing.
        CHECK(run(v,R"sq(
function counter_factory(start) {
    local total=start
    return function(x) { total+=x; return total }
}
function branch_factory(flag) {
    if(flag) return function(x) {
        local big=4294967297, other=4294967298
        local i=x, limit=x
        if(x==3) ++limit
        for(local k=0;k<2;k++) i+=limit
        return i+big-other
    }
    return function(x) { return x>0 ? 4294967297 : 4294967298 }
}
function literal_calls(n) {
    local f=branch_factory(n)
    return f(3)+f(0)
}
function ignored_result(n) {
    local f=function(x) { if(x==0) return; return x }
    f(n)
    return n+5
}
function closure_this(n) {
    local f=function() { return this.receiver_value }
    return f()
}
function closure_type(n) {
    local f=function(x) { return typeof x }
    return f(n)
}
receiver_value<-44
function recursive_sum(n) {
    if(n<=0) return 0
    return n+recursive_sum(n-1)
}
function recursive_error(n) {
    if(n<=0) return 10/n
    return 1+recursive_error(n-1)
}
function tail_swap(n,x,y) {
    if(n<=0) return x
    return tail_swap(n-1,y,x)
}
function counters(n) {
    local a=counter_factory(1), b=counter_factory(10)
    local t=0
    for(local i=0;i<n;i++) t+=a(1)+b(2)
    return t
}
function handlers(n) {
    local state=2
    local fs=[function(x) { state+=x;return state },function(x) { state*=x;return state }]
    local f=fs[n]
    return f(3)+state
}
function mixed_branch(n) {
    local f=function(x) {return x+2}
    local g=n ? f : 10000
    return g(3)+1
}
function mixed_list(n) {
    local fs=[function(x){return x+2},10000]
    local f=fs[n]
    return f(3)+1
}
function escape_tag(n) {
    local f=function(x) { return x }
    local g=function(x) { return x+1 }
    return f(g)
}
function saved_cell(n) {
    local f=null
    { local x=n; f=function(v){x+=v;return x} }
    local x=88
    return f(3)+x
}
class ScalarBase { function read(index) { return 0 } }
class ScalarChild extends ScalarBase {
    data=null
    constructor(v) { this.data=[v,v+2] }
    function read(index) { return this.data[index] }
}
class CellBuffer extends ScalarBase {
    data=null
    constructor() { this.data=[3,5,7,11,13,17] }
    function read(i) { return this.data[i] }
    function write(i,v) { this.data[i]=v }
}
function indexed_cells(n) {
    local b=CellBuffer()
    local x=b.read(n)
    b.write(n,100+x)
    return b.read(n)+b.read(0)+b.read(5)
}
function cell_store(n) {
    local b=CellBuffer()
    b.write(n,42)
    return b.read(1)
}
function graph_read(n) {
    local item=ScalarChild(5)
    return item.read(n)+1
}
function graph_negative(n) {
    local item=ScalarChild(1.25)
    return -item.read(n)
}
function proxy_read(n) {
    local parent={x=3}, child={y=7}
    child.setdelegate(parent)
    local item=ScalarChild(n)
    return child.x+item.read(1)
}
function shadow_delegate(n) {
    local parent={x=3}, child={setdelegate=42}
    child.setdelegate(parent)
    local item=ScalarChild(n)
    return child.x+item.read(1)
}
function early_read(n) {
    local parent={x=3}, child={y=7}
    local x=child.x
    child.setdelegate(parent)
    local item=ScalarChild(n)
    return x+item.read(1)
}
for(local i=0;i<4;i++) {
    if(literal_calls(1)!=9 || literal_calls(0)!=8589934595) throw "conditional closure literals"
    if(ignored_result(0)!=5 || ignored_result(2)!=7 || closure_this(i)!=44 ||
       closure_type(i)!="integer") throw "discarded results and receiver fallback"
    if(graph_negative(0)!=-1.25 || graph_negative(1)!=-3.25) throw "floating field negation"
    if(recursive_sum(8)!=36 || recursive_sum(100)!=5050) throw "recursive result"
    if(tail_swap(1000,1,2)!=1 || tail_swap(301,1,2)!=2) throw "tail argument order"
    if(recursive_error(-2)!=-5) throw "recursive base case"
    if(counters(3)!=51 || counters(0)!=0) throw "factory captures"
    if(handlers(0)!=10 || handlers(1)!=12) throw "shared capture"
    if(graph_read(1)!=8 || graph_read(0)!=6 || proxy_read(3)!=8) throw "virtual fields"
    if(indexed_cells(0)!=223 || indexed_cells(1)!=125 || indexed_cells(5)!=237 ||
       cell_store(1)!=42 || cell_store(2)!=5) throw "indexed value"
    if(mixed_branch(1)!=6 || mixed_list(0)!=6 || escape_tag(1)(3)!=4 || saved_cell(2)!=93) throw "closure values"
    local caught=0
    try { recursive_error(5) } catch(e) { caught++ }
    try { indexed_cells(-1) } catch(e) { caught++ }
    try { cell_store(6) } catch(e) { caught++ }
    try { mixed_branch(0) } catch(e) { caught++ }
    try { mixed_list(1) } catch(e) { caught++ }
    try { graph_read(2) } catch(e) { caught++ }
    try { handlers(-1) } catch(e) { caught++ }
    try { shadow_delegate(1) } catch(e) { caught++ }
    try { early_read(1) } catch(e) { caught++ }
    if(caught!=9) throw "missing guard"
}
)sq"),"local closure identities, delegated lookup order and dynamic bounds");
#if SQJIT_HAS_X64_NATIVE
        if(enabled) {
            SQJitExecutionScope scope(ctx,v);
            SQObjectPtr saved=v->temp_reg;
            SQObjectPtr stack[MAX_FUNC_STACKSIZE],out;
            stack[0]=v->_roottable;
            v->temp_reg.Null();
            CHECK(plan(v,"literal_calls") && plan(v,"ignored_result") && plan(v,"graph_negative"),
                "branching closures and floating field negation compile");
            CHECK(!plan(v,"closure_this") && !plan(v,"closure_type"),
                "unsupported closure bodies keep their original receiver and types");
            for(const char *name:{"indexed_cells","cell_store"}) {
                SQJitObjectPlan *p=plan(v,name);
                CHECK(p,"indexed array plan installed");
                if(!p) continue;
                bool load=false,store=false;
                auto *lowered=p->Lowered();
                for(SQInteger ip=0;ip<lowered->_ninstructions;++ip) {
                    load |= lowered->_instructions[ip].op==SQJIT_OP_CELL_GET;
                    store |= lowered->_instructions[ip].op==SQJIT_OP_CELL_SET;
                }
                const bool both=std::string(name)=="indexed_cells";
                CHECK(store && (!both || load),"packed range accesses in the native artifact");
                stack[1]=(SQInteger)1;
                CHECK(sqjit_object_plan_entry(stack,&out,closure(v,name))==SQ_JIT_NATIVE_RETURNED &&
                    sq_type(out)==OT_INTEGER && _integer(out)==(both?125:42),"native indexed mutation");
                // A truncated check would accept 2^32+1 as the valid index 1.
                const SQInteger misses[]={-1,6,2147483647,4294967297LL,
                    std::numeric_limits<SQInteger>::min(),std::numeric_limits<SQInteger>::max()};
                for(SQInteger index:misses) {
                    stack[1]=index;
                    out=(SQInteger)123;
                    CHECK(sqjit_object_plan_entry(stack,&out,closure(v,name))==SQ_JIT_NATIVE_GUARD_FAILED &&
                        sq_type(out)==OT_INTEGER && _integer(out)==123,"bounds miss preserves output");
                }
            }
            for(const char *name:{"recursive_sum","recursive_error","tail_swap"}) {
                CHECK(plan(v,name),"recursive scalar artifact was installed");
                if(!plan(v,name)) continue;
                const bool tail=std::string(name)=="tail_swap";
                const bool error=std::string(name)=="recursive_error";
                stack[1]=(SQInteger)(tail?1001:error?-2:8);
                stack[2]=(SQInteger)19;stack[3]=(SQInteger)31;
                CHECK(sqjit_object_plan_entry(stack,&out,closure(v,name))==SQ_JIT_NATIVE_RETURNED &&
                    sq_type(out)==OT_INTEGER && _integer(out)==(tail?31:error?-5:36),
                    "direct recursive call returns a tagged integer");
                if(tail) continue;
                stack[1]=(SQInteger)(error?5:100);
                out=(SQInteger)321;
                CHECK(sqjit_object_plan_entry(stack,&out,closure(v,name))==SQ_JIT_NATIVE_GUARD_FAILED &&
                    sq_type(out)==OT_INTEGER && _integer(out)==321,
                    "nested division and depth exits unwind without publishing");
            }
            for(const char *name:{"counters","handlers","graph_read","proxy_read"}) {
                SQJitObjectPlan *p=plan(v,name);
                CHECK(p && observe(v,name).direct.successes>0,"guarded scalar program runs natively");
                if(!p) continue;
                stack[1]=(SQInteger)1;
                out.Null();
                v->temp_reg.Null();
                SQInteger expected_value=std::string(name)=="counters"?14:std::string(name)=="handlers"?12:
                    std::string(name)=="graph_read"?8:6;
                CHECK(sqjit_object_plan_entry(stack,&out,closure(v,name))==SQ_JIT_NATIVE_RETURNED &&
                    sq_type(out)==OT_INTEGER && _integer(out)==expected_value,"direct expanded artifact result");
                stack[1]=(SQFloat)1.5;
                CHECK(sqjit_object_plan_entry(stack,&out,closure(v,name))==SQ_JIT_NATIVE_GUARD_FAILED,
                    "decline a changed scalar argument tag");
            }
            if(plan(v,"graph_read")) {
                SQObjectPtr owner(SQArray::Create(v->_sharedstate,1));
                v->temp_reg=owner;
                out=(SQInteger)123;
                stack[1]=(SQInteger)2;
                CHECK(sqjit_object_plan_entry(stack,&out,closure(v,"graph_read"))==SQ_JIT_NATIVE_GUARD_FAILED &&
                    sq_type(out)==OT_INTEGER && _integer(out)==123 && sq_type(v->temp_reg)==OT_ARRAY &&
                    _array(v->temp_reg)==_array(owner),"bounds failure preserves output and temporary");
                stack[1]=(SQInteger)0;
                CHECK(sqjit_object_plan_entry(stack,&out,closure(v,"graph_read"))==SQ_JIT_NATIVE_RETURNED &&
                    sq_type(v->temp_reg)==OT_NULL,"successful lookup releases a safely shared owner");
                v->temp_reg=SQArray::Create(v->_sharedstate,1);
                _array(v->temp_reg)->_values[0]=owner;
                CHECK(sqjit_object_plan_entry(stack,&out,closure(v,"graph_read"))==SQ_JIT_NATIVE_GUARD_FAILED &&
                    sq_type(v->temp_reg)==OT_ARRAY,"observable final release requires VM replay");
            }
            v->temp_reg=saved;
        }
#endif
        CHECK(run(v,"old_sum<-recursive_sum; recursive_sum=function(n){return 27};\n"
            "counter_factory=function(start){return function(x){return start}};\n"
            "ScalarChild.read<-function(i){return i+20};\n"),"rebind guarded closure and class methods");
        sq_collectgarbage(v);
        CHECK(run(v,"if(old_sum(3)!=30 || counters(3)!=33 || graph_read(1)!=22 || proxy_read(3)!=24) throw \"stale scalar dependency\";"),
            "weak helper and inherited method guards survive collection");
#if SQJIT_HAS_X64_NATIVE
        auto require_trace=[&](const char *name) {
            if(!enabled) return;
            SQClosure *target=closure(v,name);
            auto *jit=target ? target->_function->_jit : nullptr;
            if(!jit || !jit->_entry || !jit->_entry->_method_trace || observe(v,name).direct.successes==0) {
                printf("FAIL: no direct x64 method trace for %s\n",name);
                ++failures;
            }
        };
        // These methods run through normal bytecode dispatch. Require direct
        // execution as well as matching the interpreter on observable effects.
        CHECK(run(v,R"sq(
function frameless_probe(x) { return x+1 }
class Sample {
    x=0.0; y=0.0; z=0.0; w=0.0
    constructor(x,y,z=1.0,w=2.0) {
        this.x=x.tofloat(); this.y=y.tofloat(); this.z=z; this.w=w
    }
    function _add(b) { return Sample(this.x+b.x,this.y+b.y,this.z+b.z,this.w+b.w) }
    function scale(g) { return Sample(this.x*g,this.y*g,this.z*g,this.w*g) }
}
local gain=2.0
function change_gain(x) { gain=x }
class Mixer {
    a=null; b=null; items=null; cycles=0.0; total=0.0
    constructor() { a=Sample(0,0); b=Sample(0,0); items=[Sample(1,2),Sample(2,3)] }
    function compute(t) {
        local sum=Sample(0,0,0.0,0.0)
        foreach (item in this.items) sum=sum+item
        this.a=sum.scale(t)
        this.b=this.a+Sample(gain,-gain)
        this.cycles+=1.0
        local m=sqrt(this.a.x*this.a.x+this.a.y*this.a.y)
        this.total=(t<0.0) ? -m : m
        return { first=this.a, second=this.b }
    }
    function tick(t) {
        local pair=this.compute(t)
        return pair.first.x+pair.second.y
    }
    function exchange(left,right,n) {
        left.x=left.x+n
        right.x=right.x+left.x
        local p=left.scale(2.0)+right
        return p.y+p.x
    }
    function rank(n) {
        this.cycles+=1.0
        local x=Sample(n,0.0).scale(2.0).x
        if(x>0.0) return 1
        return x==0.0 ? 0 : -1
    }
}
mix_tick<-Mixer.tick
mix_exchange<-Mixer.exchange
mix_rank<-Mixer.rank
mix_host<-Mixer()
mix_l<-Sample(1,0)
mix_r<-Sample(2,0)
for(local i=1;i<=48;++i) {
    local t=i.tofloat()
    if(mix_host.tick(t)!=8.0*t-2.0 || mix_host.a.z!=2.0*t ||
       mix_host.b.w!=4.0*t+2.0 || mix_host.cycles!=t || mix_host.total!=sqrt(34.0*t*t))
        throw "trace arithmetic"
    mix_l.x=1.0; mix_r.x=2.0
    if(mix_host.exchange(mix_l,mix_r,t)!=3.0*(1.0+t)+2.0) throw "split inputs"
    if(mix_host.rank(0.0)!=0) throw "zero rank"
    mix_host.cycles-=1.0
}
)sq"),"trace method tree, default arguments, array loop, operators and result records");
        if(enabled) {
            SQClosure *fn=closure(v,"frameless_probe");
            CHECK(fn && !v->ci,"no active call frame between scripts");
            if(fn && !v->ci) {
                sqjit_on_function_enter(v,fn->_function);
                CHECK(!fn->_function->_jit || !fn->_function->_jit->_entry,
                    "a hot prototype without a frame cannot inspect a caller window");
            }
        }
        for(auto name:{"mix_tick","mix_exchange","mix_rank"}) require_trace(name);
        CHECK(run(v,R"sq(
local old=mix_host.a
if(mix_host.tick(1.0)!=6.0 || old==mix_host.a || old.x!=144.0) throw "retained record"
local weak=mix_host.b.weakref()
mix_host.tick(2.0)
if(weak.ref()!=null) throw "weak identity"
mix_l.x=1.0
if(mix_host.exchange(mix_l,mix_l,3.0)!=24.0 || mix_l.x!=8.0) throw "merged inputs"
local negzero=-1.0*0.0
if(mix_host.rank(negzero)!=1 || mix_host.rank(-1.0)!=-1 || mix_host.cycles!=52.0)
    throw "signed zero or replayed write"
change_gain(5.0)
if(mix_host.tick(-1.0)!=-13.0 || mix_host.cycles!=53.0 || mix_host.total!=-sqrt(34.0))
    throw "changed captured value"
mix_host.items.push(Sample(10,20))
if(mix_host.tick(1.0)!=33.0 || mix_host.cycles!=54.0) throw "changed array length"
mix_host.items.pop()
local save_root_sqrt=::sqrt
::sqrt=function(x) { return 777.0 }
mix_host.tick(2.0)
if(mix_host.total!=777.0 || mix_host.cycles!=55.0) throw "rebound root"
::sqrt=save_root_sqrt
Sample.scale<-function(n){ return Sample(20.0,30.0) }
if(mix_host.tick(1.0)!=45.0 || mix_host.cycles!=56.0) throw "rebound method"
)sq"),"trace guards preserve identity and replay side effects exactly once");
        CHECK(run(v,R"sq(
class Swatch {
    c=0.0; m=0.0; y=0.0; k=0.0
    constructor(c,m,y,k) { this.c=c; this.m=m; this.y=y; this.k=k }
    function adjust(x) { return Swatch(c+x,m-x,y+x,k-x) }
}
class Palette {
    light=null; dark=null; times=0.0; pixels=null
    constructor() {
        light=Swatch(1.0,2.0,3.0,4.0)
        dark=Swatch(5.0,6.0,7.0,8.0)
        pixels={ offset=1.0 }
    }
    function apply(amount) {
        this.light=this.light.adjust(amount)
        this.dark=this.dark.adjust(-amount)
        this.times+=1.0
        local x=this.pixels.offset
        assert(x>0.0)
        return this.times+x
    }
    function blend(f,i) {
        local values=[f,2.0,3]
        local n=values.len()
        local acc=0.0
        for(local j=0;j<n;++j) acc+=values[j]
        local weight=clamp(max(0.0,min(1.0,f)),0.0,1.0)
        local x=lerp(1.0,5.0,weight)
        local mag=hypot(3.0,4.0)
        local angle=rad2deg(deg2rad(45.0))
        local sum=pow(x,2.0)+abs(-f)+fabs(f)+tanh(f)+angle+mag
        local count=clamp(abs(-i),1,10)+max(1,i)+min(2,i)
        if(!isfinite(sum) || isnan(sum)) return -1
        if(typeof n!="integer" || !(this.light instanceof Swatch)) return -2
        return sum+count+acc+ceil(weight).tointeger()
    }
    function collect(x) {
        local tmp=this.light.adjust(x)
        this.times+=1.0
        return { name="tone", image=tmp, alias=tmp }
    }
}
tone_set<-Palette()
tone_apply<-Palette.apply
tone_blend<-Palette.blend
tone_collect<-Palette.collect
for(local i=1;i<=40;++i) {
    local t=i*0.25
    if(tone_set.apply(0.25)!=i+1.0 || tone_set.light.c!=1.0+t || tone_set.dark.k!=8.0+t)
        throw "scalar field update"
    local f=i/64.0
    local expected=pow(1.0+4.0*f,2.0)+2.0*f+tanh(f)+45.0+5.0+8.0+f+5.0+1.0
    if(fabs(tone_set.blend(f,3)-expected)>1e-10) throw "numeric intrinsic"
    local pair=tone_set.collect(f)
    if(pair.name!="tone" || pair.image!=pair.alias || pair.image.c!=1.0+t+f)
        throw "record alias"
    tone_set.times-=1.0
}
local keep=tone_set.dark
tone_set.apply(0.5)
if(keep.k!=18.0 || tone_set.dark.k!=18.5 || keep==tone_set.dark) throw "partial storage reuse"
tone_set.light.k=4
tone_set.pixels.offset=2.0
if(tone_set.apply(0.5)!=44 || tone_set.light.k!=3.5) throw "field type transition"
tone_set.pixels.offset=-1.0
local caught=false
try { tone_set.apply(1.0) } catch (e) { caught=true }
if(!caught || tone_set.times!=43.0 || tone_set.light.k!=2.5) throw "effect before failing assertion"
)sq"),"direct field loads and writes, scalar math, records and assertion replay");
        for(auto name:{"tone_apply","tone_blend","tone_collect"}) require_trace(name);
        CHECK(run(v,R"sq(
local divisor=4
function set_divisor(k) { divisor=k }
class Amount {
    raw=0.0; low=0.0; high=0.0; mode=null; valid=false
    constructor(n) { raw=n; low=n/2.0; high=n*2.0; mode=7; valid=true }
    function _unm() { return Amount(-raw) }
}
class Ledger {
    left=null; right=null; details=null; snapshot=null; ticks=0.0
    constructor() { left=Amount(0.0); right=Amount(0.0) }
    function record(amount) {
        local item=Amount(amount)
        this.left=item
        this.right= -item
        this.ticks+=1.0
        local rate=8/divisor.tointeger()
        local ok=(amount >= 0.0 && amount <= 50.0)
        this.details={valid=ok, price=amount*rate}
        this.snapshot=this.details
        return this.ticks+amount*rate
    }
    function same(a,b) {
        this.ticks+=1.0
        local val=Amount(a.raw+b.raw)
        return a==b ? val.high : val.low
    }
}
ledger_record<-Ledger.record
ledger_same<-Ledger.same
ledger<-Ledger()
function ledger_call(n) {
    local result=ledger.record(n)
    return result
}
for(local i=1;i<=32;++i) {
    if(ledger_call(i.tofloat())!=3.0*i || ledger.left.mode!=7 || !ledger.right.valid ||
       ledger.left.high!=2.0*i || ledger.right.low!= -0.5*i ||
       ledger.details!=ledger.snapshot || !ledger.details.valid) throw "ledger record"
}
local prior=ledger.right
ledger_call(34.0)
if(prior.raw!= -32.0 || ledger.right.raw!= -34.0) throw "shared replacement"
local watched=ledger.right.weakref()
ledger_call(35.0)
if(watched.ref()!=null) throw "weak replacement"
for(local j=0;j<64;++j) {
    local b=(j%2==0) ? ledger.left : ledger.right
    local x=ledger.same(ledger.left,b)
    if(x!=(j%2==0 ? 140.0 : 0.0)) throw "conditional alias guard"
}
set_divisor(2)
if(ledger_call(51.0)!=303.0 || ledger.details.valid || ledger.snapshot.price!=204.0)
    throw "outer or alternate range"
set_divisor(0)
local failed=false
try { ledger_call(52.0) } catch(e) { failed=true }
if(!failed || ledger.ticks!=100.0 || ledger.left.raw!=52.0) throw "division failure replay"
set_divisor(4)
)sq"),"trace table replacement, integer captures, identity and checked division");
        for(auto name:{"ledger_record","ledger_same"}) require_trace(name);
        if(enabled) {
            SQClosure *target=closure(v,"ledger_record");
            if(target) {
                auto *proto=target->_function;
                for(SQInteger ip=0;ip<proto->_ninstructions;++ip)
                    if(auto *site=proto->MemberCacheAt(ip)) site->Clear();
                auto before=observe(v,"ledger_record").direct.successes;
                CHECK(run(v,"for(local n=0;n<25;++n) ledger_call(4.0)"),
                      "execute after member caches are cleared");
                CHECK(observe(v,"ledger_record").direct.successes>before,"trace recovers after cache reset");
            }
        }
        // A nullable short circuit can redirect two writes to the same object.
        // Require native execution after the first (split) phase as well.
        CHECK(run(v,R"sq(
class RouteBin {
    sum=0.0
    function deposit(x) { this.sum+=x; return this.sum }
}
class Router {
    preferred=null; other=null; count=0.0
    constructor(a,b) { this.preferred=a; this.other=b }
    function routePacket(x) {
        this.count+=1.0
        local target=this.preferred || this.other
        if(!target) return -1.0
        local amount=target.deposit(x)
        local mirror=this.other && this.other.deposit(x*0.5)
        return amount+(mirror || 0.0)
    }
}
route_method<-Router.routePacket
local a=RouteBin(), b=RouteBin()
local router=Router(a,b)
for(local i=1;i<=32;++i) {
    if(router.routePacket(2.0)!=3.0*i || a.sum!=2.0*i || b.sum!=i) throw "split route"
}
router.preferred=null
for(local j=1;j<=2048;++j) {
    local y=32.0+3.0*j
    if(router.routePacket(2.0)!=y+y-1.0 || a.sum!=64.0 || b.sum!=y) throw "fallback route"
}
local end=32.0+3.0*2048
router.preferred=b
if(router.routePacket(2.0)!=2.0*end+5.0 || b.sum!=end+3.0) throw "shared route"
router.other=null
if(router.routePacket(2.0)!=end+5.0 || b.sum!=end+5.0) throw "no mirror"
router.preferred=null
if(router.routePacket(2.0)!= -1.0 || router.count!=2083.0) throw "no route"
)sq"),"short-circuit routes preserve write order through alias and null transitions");
        require_trace("route_method");
        if(enabled) {
            CHECK(observe(v,"route_method").direct.successes>32+3,
                  "the fallback route also runs natively after the guard changes");
        }
        CHECK(run(v,R"sq(
class Parcel {
    x=0.0; y=0.0; dim=2; extra=0
    constructor(a=0.0, b=0.0, z=null, d=2) {
        if(typeof a=="array") {
            this.x=a[0]
            this.y=a[1]
        } else {
            this.x=a.tofloat()
            this.y=b.tofloat()
            if(z!=null) { this.dim=3; this.extra=z }
            else { this.dim=d }
        }
    }
    function mix(t) {
        if(this.dim==2) return Parcel(this.x+t.x,this.y-t.y)
        return Parcel(77.0,88.0)
    }
    function shift(t) {
        local n=t.tofloat()
        return Parcel(-this.x*n,this.y*n)
    }
    function _add(t) { return this.mix(t) }
}
local captured=Parcel
class Transform {
    bias=1.5
    function pick(t) {
        local n=t.dim
        local a=n>1?t.x:t.y
        local b=n<=2?t.y:t.x
        local c=n<3?this.bias:t.y
        return Parcel(a+b,b+c)
    }
    function compare(t) {
        if(t.dim <=> 3) return Parcel(this.bias,t.y)
        return Parcel(t.x,this.bias)
    }
    function apply(t) {
        local a=t.dim>=2 ? t.x : 0.0
        local b=t.y
        return captured(a*b+this.bias,b*b-a)
    }
}
function replace_capture(t) { captured=t }
local bound=Parcel
class ScalarCopy {
    x=0.0
    constructor(a=0.0) {
        if(a instanceof ScalarCopy) this.x=a.x
        else if(a instanceof bound) this.x=a.y
        else this.x=a.tofloat()
    }
    function copy() { return ScalarCopy(-this.x) }
}
function replace_type(t) { bound=t }
parcel_ctor<-Parcel.constructor
parcel_mix<-Parcel.mix
parcel_shift<-Parcel.shift
parcel_apply<-Transform.apply
parcel_pick<-Transform.pick
scalar_copy<-ScalarCopy.copy
left_parcel<-Parcel(1.25,2.5)
right_parcel<-Parcel(3.5,4.25)
pair_op<-Transform()
scalar_item<-ScalarCopy(2.5)
local old=null
for(local i=0;i<12;i++) {
    local a=left_parcel, b=right_parcel
    local p=a+b, m=a.mix(b), n=a.shift(2.0), r=pair_op.apply(a)
    local sel=pair_op.pick(a)
    if(sel.x!=3.75 || sel.y!=4.0 || pair_op.compare(a).x!=1.5) throw "integer selection"
    if(p==old || p==a || p==b || p==m || p.dim!=2 || p.extra!=0) throw "escaped identity"
    if(p.x!=4.75 || p.y!=-1.75 || n.x!=-2.5 || n.y!=5.0 ||
        r.x!=4.625 || r.y!=5.0 || scalar_item.copy().x!=-2.5) throw "factory arithmetic"
    p.x=17
    if(m.x!=4.75 || a.x!=1.25 || (old!=null && old.x!=17)) throw "shared storage"
    old=p
}
)sq"),"numeric constructors, fresh instances, forwarded operators and captured classes");
        SQObjectPtr parcel;
        CHECK(_table(v->_roottable)->Get(SQObjectPtr(SQString::Create(v->_sharedstate,"Parcel")),parcel) &&
            sq_type(parcel)==OT_CLASS,"test class exists");
        if(enabled && sq_type(parcel)==OT_CLASS) {
            CHECK(observe(v,"parcel_ctor").frame.successes>0,"constructor executed on a real VM frame");
            for(const char *name : {"parcel_mix","parcel_shift","parcel_apply","parcel_pick","scalar_copy"}) {
                auto o=observe(v,name);
                CHECK(o.compilation.backend==SQ_JIT_BACKEND_X64 && o.direct.successes>0,
                    "factory executed directly on x64");
            }
            const auto &add=_class(parcel)->_metamethods[MT_ADD];
            SQJitObservation o={};
            CHECK(sq_type(add)==OT_CLOSURE && sqjit_observe_proto(_closure(add)->_function,o) &&
                o.direct.successes>0,"native forwarding method reached through arithmetic dispatch");

            // Compile only. A path that can fall off the end of the body
            // must never install a frame result or publish a partial object.
            SQObjectPtr args[MAX_FUNC_STACKSIZE];
            auto root=[&](const char *key,SQObjectPtr &value) {
                return _table(v->_roottable)->Get(SQObjectPtr(SQString::Create(v->_sharedstate,key)),value);
            };
            CHECK(root("left_parcel",args[0]),"initializer receiver");
            for(const char *name : {"parcel_ctor","parcel_mix"}) {
                SQClosure *fn=closure(v,name);
                if(!fn) { CHECK(false,"missing fallthrough probe"); continue; }
                auto *p=fn->_function;
                args[1]=p->_nparameters==2 ? args[0] : SQObjectPtr(SQFloat(1.25));
                auto saved=p->_instructions[0];
                p->_instructions[0]=SQInstruction(_OP_JMP,0,p->_ninstructions-1);
                SQJitNative probe;
                sqjit_backend_compile_proto(p,args,fn,&probe,true);
                p->_instructions[0]=saved;
                CHECK(probe._frame_return==SQJitNative::PRIVATE_RESULT,
                    "no initialization or factory plan on fallthrough");
            }
            // A borrowed receiver left in a caller-visible slot cannot be
            // published by a plan which only materializes scalar locals.
            SQClosure *fn=closure(v,"parcel_apply");
            CHECK(fn && root("left_parcel",args[1]) && root("pair_op",args[0]),"alias probe receiver");
            if(fn) {
                auto *p=fn->_function;
                auto *end=p->_instructions+p->_ninstructions;
                auto *sub=std::find_if(p->_instructions,end,[](const SQInstruction &i){return i.op==_OP_SUB;});
                CHECK(sub!=end && sub->_arg1==2,"alias probe subtraction consumes the first local");
                if(sub!=end) {
                    auto saved=*sub;
                    *sub=SQInstruction(_OP_MOVE,2,0);
                    SQJitNative probe;
                    sqjit_backend_compile_proto(p,args,fn,&probe,true);
                    *sub=saved;
                    CHECK(probe._frame_return==SQJitNative::PRIVATE_RESULT,"live receiver alias rejects numeric plan");
                }
            }
        }
        CHECK(run(v,R"sq(
local a=left_parcel, b=right_parcel
a.dim=3
if(pair_op.pick(a).y!=3.75 || pair_op.compare(a).x!=1.25) throw "opposite selection"
if((a+b).x!=77.0 || a.mix(b).y!=88.0) throw "dimension miss"
a.dim=1
if(pair_op.apply(a).x!=1.5) throw "comparison miss"
a.dim=2
b.x=3
if((a+b).x!=4.25) throw "integer field"
b.x=3.5
local p=Parcel([5,6])
if(p.x!=5 || p.y!=6 || Parcel(7,8,9).extra!=9 || Parcel(1,2,null,5).dim!=5) throw "default replay"
if(ScalarCopy(a).x!=2.5 || ScalarCopy(scalar_item).x!=2.5) throw "instance branch"
replace_type(123)
local caught=false
try { scalar_item.copy() } catch(e) { caught=true }
if(!caught) throw "invalid instanceof target"
replace_type(Parcel)
class OtherParcel {
    x=100.0; y=50.0
    constructor(a,b) { this.x=a+100.0; this.y=b }
}
class ShadowLookup {
    Parcel=OtherParcel
    function make(t) { return Parcel(t.x,t.y) }
}
class EqualInputs {
    flag=0
    constructor(a=0,b=0) {
        if(a==b) this.flag=1
        else this.flag=2
    }
}
if(ShadowLookup().make(a).x!=101.25 || EqualInputs().flag!=1 || EqualInputs(1,2).flag!=2)
    throw "shadowed class or value-dependent constructor"
if(a.mix(OtherParcel(0,1)).x!=101.25) throw "argument shape"
replace_capture(OtherParcel)
if(pair_op.apply(a).x!=104.625) throw "captured class changed"
replace_capture(Parcel)
local saved=Parcel
Parcel=OtherParcel
if((a+b).x!=104.75 || a.shift(2.0).x!=97.5) throw "root changed"
Parcel=saved
factory_calls<-0
function custom_float() { ++::factory_calls; return 6.75 }
)sq"),"branch, scalar tag, default, outer, root and class guards replay the interpreter");
        if(enabled) {
            CHECK(observe(v,"parcel_ctor").frame.guard_failures>0,"constructor guard observed");
            CHECK(observe(v,"parcel_apply").direct.guard_failures>0,"captured class or dimension guard observed");
        }
        {
            auto *delegate=_table(v->_sharedstate->_number_default_delegate);
            SQObjectPtr key=SQString::Create(v->_sharedstate,"tofloat"), original;
            auto *fn=closure(v,"custom_float");
            CHECK(fn && delegate->Get(key,original) && delegate->Set(key,SQObjectPtr(fn)),"override numeric delegate");
            CHECK(run(v,R"sq(
factory_calls=0
local p=left_parcel.mix(right_parcel)
if(factory_calls!=2 || p.x!=6.75 || p.y!=6.75) throw "delegate effects"
)sq"),"conversion override runs exactly once per field");
            CHECK(delegate->Set(key,original),"restore numeric delegate");
        }
        constructor_calls=0;
        sq_setnativedebughook(v,count_constructors);
        CHECK(run(v,"local p=left_parcel+right_parcel; if(p.x!=4.75) throw 1") && constructor_calls==1,
            "debugging observes the constructor through the forwarding operator");
        sq_setnativedebughook(v,nullptr);
        CHECK(run(v,R"sq(
Parcel.mix<-function(other) { ++::factory_calls; return other }
factory_calls=0
if((left_parcel+right_parcel)!=right_parcel || factory_calls!=1) throw "method replacement"
Parcel.mix<-parcel_mix
Parcel.constructor<-function(a,b) { ++::factory_calls; this.x=91.0 }
factory_calls=0
if(left_parcel.mix(right_parcel).x!=91.0 || factory_calls!=1) throw "constructor replacement"
Parcel.constructor<-parcel_ctor
if(left_parcel.mix(right_parcel).x!=4.75) throw "restored constructor"
Parcel._get<-function(k) {
    if(k=="Parcel") { ++::factory_calls; return ::OtherParcel }
    throw null
}
factory_calls=0
if((left_parcel+right_parcel).x!=104.75 || factory_calls!=1) throw "getter before root"
)sq"),"mutable method, constructor and _get bindings invalidate native calls before effects");
        if(sq_type(parcel)==OT_CLASS) {
            // Static replacement is legal after Lock. Reinit must acquire
            // exactly one new reference when it uses the instance freelist.
            auto *cls=_class(parcel);
            SQObjectPtr old=cls->CreateInstance();
            SQInstance *slot=_instance(old);
            old.Null();
            SQObjectPtr key=SQString::Create(v->_sharedstate,"extra");
            SQObjectPtr replacement=SQArray::Create(v->_sharedstate,0);
            CHECK(cls->NewSlot(v->_sharedstate,key,replacement,true) && !cls->_all_scalar_defaults,
                "static replacement invalidates the scalar defaults flag");
            SQUnsignedInteger refs=_array(replacement)->_uiRef;
            SQObjectPtr reused=cls->CreateInstance();
            CHECK(_instance(reused)==slot && _array(replacement)->_uiRef==refs+1,
                "recycled instance retains its reference default");
            reused.Null();
            CHECK(_array(replacement)->_uiRef==refs,"recycled default released once");
        }
        parcel.Null();
        // More simultaneously live integers than registers, with a value
        // crossing both arms of a branch and a dynamic divisor in the loop.
        CHECK(run(v,R"sq(
            function mix_lane(x,y,z) { return ((x^y)&255)+z }
            function int_pressure(n,seed) {
                local a=seed,b=n,c=3,d=4,e=5,f=6,g=7,h=8,j=9,k=10
                for(local i=0;i<n;i++) {
                    local old=a
                    a=mix_lane(b,c,k)
                    if ((i&1)!=0) b=(a+7)*3
                    else b=c-11
                    c=d+old; d=e^b; e=f+i; f=g-h; g=h+j; h=j-k; j=k+i
                    k=(old/(i+1))%127
                }
                return a+b+c+d+e+f+g+h+j+k
            }
            function dead_div(n) {
                local x=mix_lane(n,17,3)
                local dead=x/n
                return n+1
            }
            function select_bits(flag,x,y) {
                local a=x+0,b=y+0,z=0
                if ((flag&1)!=0) z=((a>>>1)^3988292384)&4294967295
                else z=b>>>1
                return z
            }
            function select_math(flag,x) {
                local a=x+0
                if (flag) a=(a+7)*3
                else a=a-11
                return a
            }
            function keep_both(flag,x) {
                local kept=17,a=x+0
                if (flag) { kept=a+7; a=kept*3 }
                else a=a-11
                return kept+a
            }
            function skip_div(flag,x) {
                local a=x+0
                if (flag) a=a/0
                else a=a+3
                return a
            }
            for (local i=0;i<8;i++) {
                if (int_pressure(13,-51)!=658 || int_pressure(0,-51)!=1 ||
                    int_pressure(1,-51)!=-66 || int_pressure(31,-51)!=5575 ||
                    int_pressure(-2,-51)!=-1) throw "incorrect integer register reuse"
                if (select_bits(1,4294967295,16)!=2454158559 || select_bits(0,4294967295,16)!=8 ||
                    select_math(1,-13)!=-18 || select_math(0,-13)!=-24 ||
                    keep_both(1,17)!=96 || keep_both(0,17)!=23 || skip_div(0,9)!=12)
                    throw "incorrect integer selection"
                if (dead_div(2)!=3) throw "unused division"
            }
            local caught=false
            try { dead_div(0) } catch (e) { caught=true }
            if (!caught) throw "lost division by zero"
        )sq"),"integer liveness, if conversion and retained traps");
        if(enabled) {
            for(auto name:{"int_pressure","dead_div"})
                CHECK(plan(v,name) && observe(v,name).direct.successes>0,"private integer body executes natively");
            for(auto name:{"select_bits","select_math","keep_both","skip_div"}) {
                auto *fn=closure(v,name);
                auto *entry=fn && fn->_function->_jit ? fn->_function->_jit->_entry : nullptr;
                if(!entry || !entry->_code.MappedSize() || !observe(v,name).direct.successes) {
                    printf("FAIL: expected native conditional in %s\n",name);
                    ++failures;
                    continue;
                }
                const auto *begin=static_cast<const unsigned char *>(entry->_code.Entry());
                const auto *end=begin+entry->_code.MappedSize();
                const unsigned char cmovne[]={0x48,0x0f,0x45,0xc2};
                bool selected=std::search(begin,end,cmovne,cmovne+sizeof(cmovne))!=end;
                CHECK(selected==(std::string(name).find("select_")==0),
                    "if conversion requires one live result and nontrapping arms");
            }
        }
        // The benchmark runner checks values but can silently fall back to
        // interpretation. Require these unmodified programs to return from
        // their machine code as well, including at zero and one iteration.
        size_t result_index=0;
        for(const char *kernel:{"generator_stream","default_params_varargs","closure_event_bus",
            "closure_stateful_prng","closure_pipeline","closure_map_reduce",
            "oo_shapes_polymorphic","oo_state_machine","oo_ring_queue",
            "oo_bank_ledger","delegate_proxy_props","oo_expr_ast_eval","sieve_primes",
            "knapsack_01_dp","heapsort_small","mergesort_int","levenshtein_dp","dijkstra_small",
            "float_call","binary_search","array_write","array_higher_order","try_catch_hot_guard",
            "object_member_write_fallback","oo_lru_cache","oo_method_loop","matrix","nbody_step",
            "array_float","grid_2d_life","lu_solve_4x4","oo_particle_pool","table_nested_index",
            "window_distinct","record_shapes","undo_history","spatial_grid","path_normalize",
            "sheet_recalc","sparse_matvec","mixed_samples"}) {
            const std::string base=kernel;
            std::ifstream script("benchmarks/cases/"+base+"/"+base+".nut");
            std::ostringstream source;
            source<<script.rdbuf();
            CHECK(script.is_open() && run(v,source.str().c_str()),"load unchanged scalar benchmark");
            const std::string name=base+"_kernel";
            const bool extended = base=="window_distinct" || base=="record_shapes" || base=="undo_history" ||
                                  base=="spatial_grid" || base=="path_normalize" ||
                                  base=="sheet_recalc" || base=="sparse_matvec" || base=="mixed_samples";
            std::vector<SQInteger> sizes{3,17,0,1,63,128};
            if(base=="closure_pipeline" || base=="closure_map_reduce")
                sizes.insert(sizes.end(), {2,11,31,32,33,65,129,1027,4099});
            if(extended) sizes.push_back(1031);
            if(base=="mixed_samples") sizes.insert(sizes.end(), {2,47,48,64,65,255,256,257});
            if(base=="spatial_grid") sizes.push_back(65537);
            if(base=="path_normalize") sizes.push_back(300000);
            for(SQInteger n:sizes) {
                SQFloat value=0;
                CHECK(call(v,name.c_str(),n,value),"scalar benchmark call");
                if(!enabled) { scalar_results.push_back(value); continue; }
                SQFloat reference=scalar_results[result_index++];
                CHECK(value==reference,"scalar benchmark agrees with interpreter");
                if(n==3 || n==17) continue;
                // In particular, LRU inlines a getter whose receiver must
                // still be visible at the base of the shared argument window.
                const bool indexed = extended || base=="oo_shapes_polymorphic" || base=="oo_bank_ledger" ||
                    base=="oo_lru_cache" || base=="oo_method_loop" || base=="matrix" ||
                    base=="nbody_step" || base=="array_float" || base=="grid_2d_life" ||
                    base=="lu_solve_4x4" || base=="oo_particle_pool" || base=="table_nested_index";
                auto *fn=closure(v,name.c_str());
                auto *jit=fn ? fn->_function->_jit : nullptr;
                auto *entry=jit ? jit->_entry : nullptr;
                if(!entry || !entry->_code.Entry() || (indexed ?
                    (entry->_object_plan || entry->_code.MappedSize() ||
                     observe(v,name.c_str()).compilation.backend!=SQ_JIT_BACKEND_X64) :
                    !entry->_object_plan)) {
                    printf("FAIL: no native %s plan for %s\n",indexed ? "arena" : "scalar",kernel);
                    ++failures;continue;
                }
                SQObjectPtr stack[MAX_FUNC_STACKSIZE],out;
                stack[0]=v->_roottable;stack[1]=n;
                SQJitExecutionScope scope(ctx,v);
                v->_lasterror=(SQInteger)789;
                auto enter=(SQJitNativeObjectFn)entry->_code.Entry();
                SQInteger status=enter(stack,&out,fn);
                if(base=="sheet_recalc" && n==1031) {
                    // The previous arena exhausted its spill budget here.
                    // Check the interpreter checksum without VM rescue.
                    stack[1]=(SQInteger)131070;
                    SQObjectPtr long_result;
                    CHECK(enter(stack,&long_result,fn)==SQ_JIT_NATIVE_RETURNED &&
                        sq_type(long_result)==OT_INTEGER && _integer(long_result)==1065087960,
                        "loop-local work queue stays native past descriptor growth limit");
                }
                if(base=="try_catch_hot_guard")
                    CHECK(sq_type(v->_lasterror)==OT_INTEGER && _integer(v->_lasterror)==(n<64 ? 789 : 1),
                        "publish the last caught error only when the throw executed");
                if(status!=SQ_JIT_NATIVE_RETURNED || !sq_isnumeric(out) || tofloat(out)!=reference) {
                    printf("FAIL: direct native result for %s(%lld)\n",kernel,(long long)n);
                    ++failures;
                }
            }
        }
        CHECK(run(v,R"sq(
function mixed_mutation(n) {
    local a=array(3,0)
    a[0]=n+1.5
    a[0]++
    local old=a[0]++
    a[0]+=1
    return old+a[0]
}
function mixed_iteration(n) {
    local a=array(3,0)
    a[0]=n+0.125
    a[1]=null
    local sum=0.0
    foreach(v in a) if(v!=null) sum+=v
    return sum
}
function mixed_literal(n) {
    local a=[n,1.5,null]
    a.append(2.25)
    return a[0]+a[1]+a[3]
}
for(local n=0;n<10;++n) {
    if(mixed_mutation(n)!=2*n+7.0 || mixed_iteration(n)!=n+0.125 || mixed_literal(n)!=n+3.75)
        throw "unsupported mixed operations"
}
function mixed_wide(n) {
    local a = array(4, null)
    local v = 9007199254740993
    if(n & 1) v = 0.125
    a[0] = v
    a[1] = 9007199254740992
    local diff = a[0] - a[1]
    a[2] = diff
    return a[2] * 1.0
}
function mixed_math(n) {
    local a = array(64, 0.0)
    local sum = 0.0
    for(local i = 0; i < n; ++i) {
        local v = i - 7
        if(i % 3 == 0) v = null
        else if(i % 3 == 1) v = -0.125
        local s = (a[i & 63] = v)
        local x = a[(i+63) & 63]
        if(x != null && s != null) sum += 0.5 * (x*s + 3)
        if(null == x) sum -= 0.25
    }
    return sum
}
function mixed_guard(n) {
    local a = array(3, null)
    a[n] = 30
    return a[0] * 1.0
}
function scratch_growth(n) {
    local total = 0.0
    for(local j = 0; j < n; ++j) {
        local a = [j * 0.5]
        local b = a
        for(local i = 0; i < (j & 127); ++i) b.append(i * 0.125)
        total += a.len() + a[0] + b.pop()
    }
    return total
}
function retained_array(n) {
    local a = [1], total = 0
    for(local i = 0; i < n; ++i) {
        local b = [i]
        total += a[0]
        a = b
    }
    return total
}
function aliased_growth(n) {
    local a = [10], b = [20], total = 0
    for(local i = 0; i < n; ++i) {
        local c = (i & 1) ? a : b
        c.append(i)
        total += a[a.len()-1] + b[b.len()-1]
    }
    return total
}

for(local j=0;j<3;++j) {
    if(mixed_guard(0)!=30.0) throw "mixed array store"
    local caught=0
    foreach(i in [-1,1,3]) {
        try { mixed_guard(i) } catch(e) { ++caught }
    }
    if(caught!=3) throw "mixed arithmetic or bounds guard"
}
)sq"),"private array guards replay ordinary errors");
        if(enabled) {
            auto *fn=closure(v,"mixed_guard");
            auto *jit=fn ? fn->_function->_jit : nullptr;
            auto *entry=jit ? jit->_entry : nullptr;
            CHECK(entry && entry->_code.Entry(),"mixed guard compiles");
            if(entry && entry->_code.Entry()) {
                SQJitExecutionScope scope(ctx,v);
                SQObjectPtr stack[MAX_FUNC_STACKSIZE],out;
                stack[0]=v->_roottable;
                auto enter=(SQJitNativeObjectFn)entry->_code.Entry();
                for(SQInteger index:{-1,1,3}) {
                    stack[1]=index;
                    CHECK(enter(stack,&out,fn)==SQ_JIT_NATIVE_GUARD_FAILED,
                        "mixed null and bounds errors require VM replay");
                }
            }
        }
        for(const char *name:{"mixed_wide","mixed_math","scratch_growth","retained_array","aliased_growth"}) {
            for(SQInteger n:{2,1,0,3,31,32,33,67,129,2000}) {
                SQFloat value=0;
                CHECK(call(v,name,n,value),"array representation probe");
                if(!enabled) { scalar_results.push_back(value); continue; }
                SQFloat reference=scalar_results[result_index++];
                CHECK(value==reference,"array result agrees with interpreter");
                auto *fn=closure(v,name);
                auto *jit=fn ? fn->_function->_jit : nullptr;
                auto *entry=jit ? jit->_entry : nullptr;
                if(!entry || !entry->_code.Entry() || entry->_object_plan || entry->_code.MappedSize()) {
                    printf("FAIL: expected array arena for %s\n",name);
                    ++failures; continue;
                }
                SQJitExecutionScope scope(ctx,v);
                SQObjectPtr stack[MAX_FUNC_STACKSIZE],out;
                stack[0]=v->_roottable; stack[1]=n;
                auto enter=(SQJitNativeObjectFn)entry->_code.Entry();
                CHECK(enter(stack,&out,fn)==SQ_JIT_NATIVE_RETURNED && sq_isnumeric(out) &&
                    tofloat(out)==reference,"direct numeric array result");
            }
        }
        CHECK(run(v,R"sq(
function replace_stage(idx) {
    local make=function(delta) {
        local s=delta*2
        return function(x) { return (s=s+delta+x) }
    }
    local a=[make(2),make(5),make(3)]
    local total=0
    for(local i=0;i<7;i++) {
        if(i==3) a[idx]=make(8)
        foreach(k,f in a) { f(i); total+=f(k+i) }
    }
    return total
}
function keep_stage(n) {
    local make=function(s) { return function(x) { s+=x; return s } }
    local a=[make(1),make(2)]
    local old=a[0]
    if(n==1) a[0]=a[1]
    else a[0]=make(8)
    local v=old(2)
    foreach(f in a) v=v*10+f(1)
    return v
}
function weighted(a,b) { return function(x) { return b-x*a } }
function evolving(a,b) { return function(x) { a+=1; return x*a+b } }
function sum_offsets(x,fn) {
    local s=-5
    for(local i=-2;i<5;i++) s+=fn(x+i)
    return s
}
function choose_weight(n) {
    local a=weighted(-3,4),b=weighted(7,-9)
    local fn=(n&1)?a:b
    return sum_offsets(n,fn)
}
function choose_state(n) {
    local a=evolving(2,1),b=evolving(5,3)
    local fn=(n&1)?a:b
    local total=sum_offsets(n,fn)
    return total+sum_offsets(n+1,fn)
}
function with_receiver(fn) { return this==null ? 0 : fn(2) }
function needs_receiver(n) {
    local f=weighted(3,7)
    return with_receiver(f)
}
for(local j=0;j<4;j++) {
    if(keep_stage(0)!=393 || keep_stage(1)!=334) throw "callback alias lost"
    if(needs_receiver(j)!=1) throw "callback receiver lost"
    local caught=0
    try { replace_stage(-1) } catch(e) { caught++ }
    try { replace_stage(3) } catch(e) { caught++ }
    if(caught!=2) throw "replacement bounds"
}
)sq"),"private callbacks and aliases across replacement");
        for(const char *name:{"replace_stage","choose_weight","choose_state"}) {
            const bool replace=std::string(name)=="replace_stage";
            for(SQInteger n : {1,0,2,1,-7,39}) {
                if(replace && (n<0 || n>2)) continue;
                SQFloat value=0;
                CHECK(call(v,name,n,value),"closure probe");
                if(!enabled) scalar_results.push_back(value);
                else CHECK(value==scalar_results[result_index++],"closure probe agrees with interpreter");
            }
            if(!enabled) continue;
            auto *compiled=plan(v,name);
            if(!compiled) { printf("FAIL: missing callback plan for %s\n",name); ++failures; continue; }
            SQJitExecutionScope scope(ctx,v);
            SQObjectPtr stack[MAX_FUNC_STACKSIZE],out;
            stack[0]=v->_roottable;
            stack[1]=(SQInteger)(replace?1:39);
            CHECK(sqjit_object_plan_entry(stack,&out,closure(v,name))==SQ_JIT_NATIVE_RETURNED &&
                sq_type(out)==OT_INTEGER && _integer(out)==scalar_results[result_index-1],"direct callback return");
            if(std::string(name)=="choose_weight") {
                auto *body=compiled->Lowered();
                for(SQInteger ip=0; ip<body->_ninstructions; ++ip) {
                    auto &op=body->_instructions[ip];
                    CHECK(op.op!=_OP_JMP || op._arg1>=0,"constant affine loop eliminated");
                }
                for(SQInteger n : {std::numeric_limits<SQInteger>::min(),std::numeric_limits<SQInteger>::max()}) {
                    stack[1]=n;
                    SQUnsignedInteger x=(SQUnsignedInteger)n;
                    SQUnsignedInteger expected=(x&1) ? x*21+44 : 0-x*49-117;
                    CHECK(sqjit_object_plan_entry(stack,&out,closure(v,name))==SQ_JIT_NATIVE_RETURNED &&
                        sq_type(out)==OT_INTEGER && (SQUnsignedInteger)_integer(out)==expected,
                        "folded integer sum wraps at machine width");
                }
            } else if(replace) {
                for(SQInteger k : {-1LL,3LL,4294967297LL}) {
                    stack[1]=k;
                    out=(SQInteger)777;
                    CHECK(sqjit_object_plan_entry(stack,&out,closure(v,name))==SQ_JIT_NATIVE_GUARD_FAILED &&
                        sq_type(out)==OT_INTEGER && _integer(out)==777,"replacement guard preserves output");
                }
            }
        }
        if(enabled) {
            CHECK(!plan(v,"keep_stage"),"escaping callback requires independent storage");
            CHECK(!plan(v,"needs_receiver"),"do not scalarize a managed receiver");
            auto *fn=closure(v,"closure_map_reduce_kernel");
            if(plan(v,"closure_map_reduce_kernel")) {
                SQJitExecutionScope scope(ctx,v);
                SQObjectPtr stack[MAX_FUNC_STACKSIZE],out;
                stack[0]=v->_roottable; stack[1]=(SQInteger)31;
                for(const char *name : {"make_affine_closure","apply_sum16"}) {
                    auto *root=_table(stack[0]);
                    SQObjectPtr key=SQString::Create(v->_sharedstate,name),saved;
                    CHECK(root->Get(key,saved) && root->Set(key,SQObjectPtr(fn)),"rebind closure helper");
                    out=(SQInteger)99;
                    CHECK(sqjit_object_plan_entry(stack,&out,fn)==SQ_JIT_NATIVE_GUARD_FAILED &&
                        sq_type(out)==OT_INTEGER && _integer(out)==99,"guard both factory and higher-order helper");
                    CHECK(root->Set(key,saved),"restore closure helper");
                }
            }
        }
        CHECK(run(v,R"sq(
function inc_index(k) {
    local a=array(64,9),alias=a
    local old=a[k]++
    local inc=++alias[k]
    local dec=--a[k]
    local last=alias[k]--
    a[k]++
    alias[k]--
    return old*10000+inc*1000+dec*100+last*10+a[k]
}
function large_values(n) {
    local a=array(96,0.5)
    for(local i=0;i<n;i++) {
        local k=i%95
        a[k]=a[95]+i*0.25
        a[95]=a[k]+0.125
    }
    return a[95]+a[n%95]
}
function record_key(n) {
    local t={v=1,prev=null},a=t
    if(n!=0) a.opt <- 11
    if("prev" in t) t.v=t.v+1
    if(n==2) a.missing=3
    return t.opt+t.v
}
function take_item(n) {
    local a=[17],alias=a
    if(n==0) alias.pop()
    return a.pop()
}
function pop_read(n) {
    local a=[2,5,7],alias=a
    alias.pop()
    return a[n]
}
function pop_float(n) {
    local a=[0.25,0.5]
    local x=a.pop()
    a.append(x+n*0.5)
    return x+a.pop()
}
function keep_slice(n) {
    local saved=["init"]
    local total=0
    for(local i=0;i<n;i++) {
        local s="ABCD".slice(i&1,3)
        local tmp=[s]
        if(i%5==0) saved=tmp
        total+=saved[0][0]
    }
    return total
}
function dynamic_fields(n) {
    local k=(n&1)?"a":"b"
    local row={a=1,b=2}
    row[k]=n
    return row.a*3+row.b
}
function record_growth(n) {
    local total=0.25,prev=null
    for(local i=0;i<n;i++) {
        total+=1.5
        local row={v=i,prev=prev}
        total+=row.v
        if(row.prev!=null) total+=row.prev.v
        prev=row
    }
    return total
}
function float_field(n) {
    local t={v=0.25}
    t.v=t.v+n*0.5
    return t.v
}
)sq"),"define array update, stack, view lifetime and record probes");
        for(const char *name : {"inc_index","large_values","record_key","take_item","pop_read",
                                 "pop_float","keep_slice","dynamic_fields","float_field","record_growth"}) {
            const std::string which=name;
            SQInteger sample=which=="record_growth" ? 1025 :
                which=="large_values" || which=="keep_slice" ? 100 :
                which=="inc_index" ? 63 : which=="dynamic_fields" ? 6 :
                which=="pop_float" || which=="float_field" ? 10 : 1;
            SQFloat value=0;
            for(SQInteger n : {SQInteger(1),SQInteger(1),sample}) {
                CHECK(call(v,name,n,value),"probe warmup");
                if(!enabled) scalar_results.push_back(value);
                else CHECK(value==scalar_results[result_index++],"probe agrees with interpreter");
            }
            if(!enabled) continue;
            auto *fn=closure(v,name);
            auto *jit=fn ? fn->_function->_jit : nullptr;
            auto *entry=jit ? jit->_entry : nullptr;
            if(!entry || !entry->_code.Entry() || entry->_object_plan || entry->_code.MappedSize()) {
                printf("FAIL: no native arena for %s\n",name);
                ++failures;
                continue;
            }
            SQJitExecutionScope scope(ctx,v);
            auto enter=(SQJitNativeObjectFn)entry->_code.Entry();
            SQObjectPtr stack[MAX_FUNC_STACKSIZE],out;
            stack[0]=v->_roottable;
            auto probe=[&](SQInteger arg, bool success, SQFloat expected=0) {
                stack[1]=arg;
                out=(SQInteger)123;
                SQInteger status=enter(stack,&out,fn);
                if(success ? (status!=SQ_JIT_NATIVE_RETURNED || !sq_isnumeric(out) || tofloat(out)!=expected)
                           : (status!=SQ_JIT_NATIVE_GUARD_FAILED || sq_type(out)!=OT_INTEGER || _integer(out)!=123)) {
                    printf("FAIL: native guard/result for %s(%lld)\n",name,(long long)arg);
                    ++failures;
                }
            };
            if(which=="inc_index") {
                for(SQInteger k : {-1,64}) probe(k,false);
                probe(4294967297LL,false);
            } else if(which=="record_key") {
                probe(0,false); // missing read
                probe(2,false); // assignment to a missing field
            } else if(which=="take_item") {
                probe(0,false);
                auto *delegates=_table(v->_sharedstate->_array_default_delegate);
                SQObjectPtr key=SQString::Create(v->_sharedstate,"pop"),original;
                CHECK(delegates->Get(key,original) && delegates->Set(key,SQObjectPtr(fn)),"replace pop");
                probe(1,false);
                CHECK(delegates->Set(key,original),"restore pop");
            } else if(which=="pop_read") {
                probe(2,false);
            }
            probe(sample,true,scalar_results[result_index-1]);
        }
        CHECK(run(v,R"sq(
class FieldBox {
    data=null
    other=null
    bias=0.125
    constructor(k) {
        this.data=array(8,k*0.0625)
        this.other=array(8,k*0.5+0.125)
    }
    function step(n) {
        local acc=this.data[7]
        for(local i=0;i<n;i++) {
            local k=i&7
            local cur=this.data[k]
            this.data[k]=cur*0.5+this.data[(i+1)&7]*0.25+this.bias
            acc+=this.data[k]
        }
        return acc
    }
    function mixed(n) {
        local acc=this.data[0]
        for(local i=0;i<n;i++) {
            acc+=this.data[i&7]+this.other[(i+3)&7]*0.25
        }
        return acc
    }
    function swap(n) {
        local acc=this.data[0]
        for(local i=0;i<n;i++) {
            local t=this.data
            this.data=this.other
            this.other=t
            acc+=this.data[i&7]+this.other[(i+3)&7]*0.25
        }
        return acc
    }
}
function field_loop(n) {
    local a=FieldBox(3),b=FieldBox(11),s=0.0
    for(local i=0;i<4;i++) {
        local x=(i&1)?a:b
        s+=x.mixed(n)+x.step(n)+x.swap(n)+x.step(n+1)
    }
    return s
}
function field_index(index) {
    local obj=FieldBox(3)
    for(local i=0;i<40;i++) obj.data.append(i*0.25)
    local a=obj.data[1]
    local alias=obj
    alias.data=obj.other
    local b=obj.data[2]
    obj.data[0]=0.5
    local c=(obj.bias=1.0)
    return obj.data[index]+a+b+c
}
function field_grow(n) {
    local obj=FieldBox(2)
    local x=obj.data[2]
    local a=obj.data
    for(local i=0;i<n;i++) a.append((i+1)*0.5)
    return x+obj.data[n+7]
}
class FieldWide {
    a=1.0
    b=2
    c=3
    d=4
    e=5
    f=6
    g=7
    h=8
    i=9
    j=10
    k=11
    l=12
    m=13
    p=16.0
    q=17.0
    values=null
    constructor(seed) { this.values=array(8,seed) }
}
function field_wide(n) {
    local x=FieldWide(11),s=0
    for(local i=0;i<n;i++) {
        local y=FieldWide(i)
        x.values.append(i)
        local j=i&7
        x.values[j]=x.values[j]+y.values[0]
        s+=x.values[j]
        x.q=x.q+0.5
        x.p=x.p+x.q
    }
    return x.p+x.q+s
}
function key_value(n) {
    local x=FieldWide(n), key="p"
    x[key]=0.5
    local y=x[key]
    for(local i=0;i<n;i++) {
        x.values.append(i)
        x[key]=x[key]+x.a
        y+=x[key]
    }
    return y+key.len()
}
)sq"),"define array field, receiver and class layout probes");
        for(const char *name : {"field_loop","field_grow","field_wide","key_value","field_index"}) {
            const bool indexed = std::string(name) == "field_index";
            for(SQInteger n : {3,1,0,7,8,33,131}) {
                if(indexed && n >= 8) continue;
                SQFloat value=0;
                CHECK(call(v,name,n,value),"field probe call");
                if(!enabled) { scalar_results.push_back(value); continue; }
                CHECK(value==scalar_results[result_index++],"member access matches interpreter after alias and storage changes");
            }
            if(enabled) CHECK(observe(v,name).direct.successes>0 && !plan(v,name),
                "array field probe executes on the native arena path");
        }
        if(enabled) {
            auto *fn=closure(v,"field_index");
            auto *entry=fn && fn->_function->_jit ? fn->_function->_jit->_entry : nullptr;
            CHECK(entry && entry->_code.Entry() && !entry->_object_plan,"indexed field uses native arena");
            if(entry && entry->_code.Entry()) {
                SQJitExecutionScope scope(ctx,v);
                auto enter=(SQJitNativeObjectFn)entry->_code.Entry();
                SQObjectPtr stack[MAX_FUNC_STACKSIZE],out;
                stack[0]=v->_roottable;
                const SQInteger indices[]={0,-1,8,4294967297LL,7};
                for(SQInteger index : indices) {
                    stack[1]=index; out=(SQInteger)123;
                    SQInteger status=enter(stack,&out,fn);
                    if(index==0 || index==7) {
                        CHECK(status==SQ_JIT_NATIVE_RETURNED && sq_type(out)==OT_FLOAT &&
                            _float(out)==(index ? 4.4375 : 3.3125),"field replacement and retry reload the right array");
                    } else {
                        CHECK(status==SQ_JIT_NATIVE_GUARD_FAILED && sq_type(out)==OT_INTEGER &&
                            _integer(out)==123,"field bounds guard preserves the result");
                    }
                }
            }
        }
        std::ifstream arena_cases("test/cpp/arena_lifetimes.nut");
        std::ostringstream arena_source;
        arena_source << arena_cases.rdbuf();
        CHECK(arena_cases && run(v,arena_source.str().c_str()),"load private object lifetime cases");
        for(SQInteger n : {8,1,0,-1,3,31,513}) {
            SQFloat value=0,total=0,sum=0;
            for(SQInteger i=0;i<n;++i) {
                sum+=4.5+((i&7)>4 ? 0.5 : 0.125);
                total+=sum;
                total+=4.25;
            }
            CHECK(call(v,"series_total",n,value) && value==total+4.0,
                "scalarized nested loop preserves the seed and handles both arms and default arguments");
            SQInteger count=std::max<SQInteger>(0,n);
            CHECK(call(v,"changed_alias",n,value) && value==count*(count+4.0),
                "writes through an alias must remain visible after advancing to a fresh instance");
        }
        if(enabled) {
            auto *fn=closure(v,"series_total");
            auto *artifact=plan(v,"series_total");
            CHECK(artifact && artifact->calls_inlined>=8 && artifact->allocations_removed>=5 &&
                observe(v,"series_total").frame.successes,"nested scalar replacement executes on a VM frame");
            if(artifact) {
                SQJitExecutionScope scope(ctx,v);
                SQObjectPtr stack[MAX_FUNC_STACKSIZE],out;
                stack[0]=v->_roottable;
                stack[1]=(SQInteger)1;
                auto direct = [&](bool hit) {
                    out=(SQInteger)37;
                    auto status=sqjit_object_plan_entry(stack,&out,fn);
                    if(hit) CHECK(status==SQ_JIT_NATIVE_RETURNED && sq_type(out)==OT_FLOAT && _float(out)==12.875,
                        "restoring bindings allows a scalarized retry");
                    else CHECK(status==SQ_JIT_NATIVE_GUARD_FAILED && sq_type(out)==OT_INTEGER && _integer(out)==37,
                        "changed nested binding guards before returning a value");
                };
                direct(true);
                CHECK(run(v,"saved_series_sqrt <- sqrt; ::sqrt = function(x) { return 9.0 }"),"change root math binding");
                direct(false);
                CHECK(run(v,"if(series_total(1)!=30.25) throw \"changed sqrt\"; ::sqrt = saved_series_sqrt"),"changed math runs in VM");
                direct(true);
                CHECK(run(v,"saved_series_fn <- Readout.series; Readout.series <- function(x,g=0.5) { return g }"),
                    "change method with defaults");
                direct(false);
                CHECK(run(v,"Readout.series <- saved_series_fn"),"restore default method");
                direct(true);
                CHECK(run(v,"Readout.sqrt <- function(x) { return 10.0 }"),"shadow root builtin on class");
                direct(false);
            }
        }
        for(const char *name : {"scratch_ticks","keep_links","keep_chain","keep_many","keep_previous","optional_link","optional_reading","required_number",
                "walk_values","resize_alias","wide_fields","independent_fields","switch_sample","missing_policy","checked_walk",
                "alternating_readings"}) {
            for(SQInteger n : {7,0,1,253,254,255,256,257,513,4099}) {
                SQFloat value=0;
                CHECK(call(v,name,n,value),"arena lifetime case returns a number");
                if(!enabled) scalar_results.push_back(value);
                else CHECK(value==scalar_results[result_index++],"arena lifetime and field updates match the interpreter");
            }
            if(!enabled) continue;
            auto *fn=closure(v,name);
            auto *entry=fn && fn->_function->_jit ? fn->_function->_jit->_entry : nullptr;
            if(!entry || !entry->_code.Entry() || entry->_object_plan || entry->_code.MappedSize()) {
                printf("FAIL: expected native arena for %s\n",name);
                ++failures;
                continue;
            }
            SQJitExecutionScope scope(ctx,v);
            auto enter=(SQJitNativeObjectFn)entry->_code.Entry();
            SQObjectPtr stack[MAX_FUNC_STACKSIZE],out;
            stack[0]=v->_roottable;
            stack[1]=(SQInteger)4099;
            CHECK(enter(stack,&out,fn)==SQ_JIT_NATIVE_RETURNED && sq_type(out)==OT_FLOAT &&
                _float(out)==scalar_results[result_index-1],"direct arena preserves live aliases after repeated allocations");
            const std::string which(name);
            const SQFloat retry = which=="optional_link" ? 2.5 : which=="required_number" ? 2.0 :
                which=="missing_policy" ? 0.75 : which=="checked_walk" ? 7.0 : 0.0;
            if(retry) {
                stack[1]=(SQInteger)-1; out=(SQInteger)123;
                CHECK(enter(stack,&out,fn)==SQ_JIT_NATIVE_GUARD_FAILED && sq_type(out)==OT_INTEGER &&
                    _integer(out)==123,"failed nested access leaves output unchanged");
                stack[1]=(SQInteger)8;
                CHECK(enter(stack,&out,fn)==SQ_JIT_NATIVE_RETURNED && sq_type(out)==OT_FLOAT &&
                    _float(out)==retry,"nested access returns its result on retry");
            }
            if(std::string(name)=="scratch_ticks" || std::string(name)=="keep_previous") {
                // One invocation exceeds the entire arena object limit.
                const SQInteger n=1050000;
                stack[1]=n;
                SQFloat total=0,previous=1,held=1,sum=0;
                if(std::string(name)=="scratch_ticks") {
                    for(SQInteger i=0;i<n;++i) {
                        sum=sum*0.5+(i&7)*0.25+0.25;
                        total+=sum+((i+3)&7);
                    }
                    total+=n; total+=sum;
                } else {
                    for(SQInteger i=0;i<n;++i) {
                        if(!(i&127)) held=previous;
                        total+=previous+i*0.25+held;
                        previous=i*0.25;
                    }
                }
                CHECK(enter(stack,&out,fn)==SQ_JIT_NATIVE_RETURNED && sq_type(out)==OT_FLOAT &&
                    _float(out)==total,"native long loop exceeds allocation cap without interpreter rescue");
            }
        }
        CHECK(run(v,R"sq(
for (local i = 0; i < 5; ++i)
    if (checked_number(0.5, true) != 0.5 || checked_number(0.5, false) != -17.0)
        throw "bad optional number"
)sq"),"nullable field accepts both branches");
        if(enabled) {
            auto *fn=closure(v,"checked_number");
            auto *entry=fn && fn->_function->_jit ? fn->_function->_jit->_entry : nullptr;
            CHECK(entry && entry->_code.Entry() && !entry->_object_plan,"optional number entered native arena");
            if(entry && entry->_code.Entry()) {
                SQJitExecutionScope scope(ctx,v);
                auto enter=(SQJitNativeObjectFn)entry->_code.Entry();
                SQObjectPtr stack[MAX_FUNC_STACKSIZE],out;
                stack[0]=v->_roottable;
                for(SQFloat f : {0.0,-0.0,1.25,std::numeric_limits<SQFloat>::infinity(),
                                 std::numeric_limits<SQFloat>::quiet_NaN()}) {
                    stack[1]=f;
                    for(bool present : {false,true}) {
                        stack[2]=present;
                        const SQFloat want=present ? f : -17.0;
                        CHECK(enter(stack,&out,fn)==SQ_JIT_NATIVE_RETURNED && sq_type(out)==OT_FLOAT &&
                            (std::isnan(want) ? std::isnan(_float(out)) :
                            (_float(out)==want && std::signbit(_float(out))==std::signbit(want))),
                            "optional fields distinguish null from zero, signed zero, infinity and NaN");
                    }
                }
                out=(SQInteger)71; stack[1]=(SQInteger)0;
                CHECK(enter(stack,&out,fn)==SQ_JIT_NATIVE_GUARD_FAILED && sq_type(out)==OT_INTEGER &&
                    _integer(out)==71,"changed input type fails before optional field conversion");
            }
        }
        for(SQFloat f : {1.0,1.5,2.0,0.0,-0.0,-2.5,-3.0,
                         std::numeric_limits<SQFloat>::infinity(),
                         -std::numeric_limits<SQFloat>::infinity(),
                         std::numeric_limits<SQFloat>::quiet_NaN()}) {
            SQInteger top=sq_gettop(v);
            sq_pushroottable(v);
            sq_pushstring(v,"compare_literal",-1);
            CHECK(SQ_SUCCEEDED(sq_get(v,-2)),"literal comparison fixture exists");
            sq_pushroottable(v);
            sq_pushfloat(v,f);
            SQFloat score=0;
            CHECK(SQ_SUCCEEDED(sq_call(v,2,SQTrue,SQTrue)) && SQ_SUCCEEDED(sq_getfloat(v,-1,&score)),
                "compare finite and special inputs to literal bounds");
            sq_settop(v,top);
            if(!enabled) { scalar_results.push_back(score); continue; }
            SQFloat reference=scalar_results[result_index++];
            CHECK(score==reference,"literal comparisons follow VM ordering");
            auto *fn=closure(v,"compare_literal");
            auto *entry=fn && fn->_function->_jit ? fn->_function->_jit->_entry : nullptr;
            if(!entry || !entry->_code.Entry() || entry->_object_plan) {
                CHECK(false,"literal comparison reached the native arena");
                continue;
            }
            SQJitExecutionScope scope(ctx,v);
            SQObjectPtr stack[MAX_FUNC_STACKSIZE],out;
            stack[0]=v->_roottable;
            stack[1]=f;
            auto enter=(SQJitNativeObjectFn)entry->_code.Entry();
            CHECK(enter(stack,&out,fn)==SQ_JIT_NATIVE_RETURNED && sq_type(out)==OT_FLOAT &&
                _float(out)==reference,"native float comparison agrees without VM fallback");
        }
        CHECK(run(v,R"sq(
local failed = false
try { optional_link(-1) } catch (e) { failed = true }
if (!failed || optional_link(8) != 2.5) throw "bad nullable update fallback"
failed = false
try { required_number(-1) } catch (e) { failed = true }
if (!failed || required_number(8) != 2.0) throw "bad optional arithmetic fallback"
failed = false
try { missing_policy(-1) } catch (e) { failed = true }
if (!failed || missing_policy(8) != 0.75) throw "bad missing policy fallback"
failed = false
try { checked_walk(-1) } catch (e) { failed = true }
if (!failed || checked_walk(8) != 7.0) throw "bad nested walk fallback"
)sq"),"interpreter raises on a null receiver and the next call succeeds");
        CHECK(run(v,R"sq(
function fixed_read(index) {
    local a=[0.25,0.5,0.75]
    local x=0.0
    for(local i=0;i<5;i++) x+=a[index]
    return x
}
function growing_read(n) {
    local a=[1.0,2.0]
    local alias=a
    for(local i=0;i<n;i++) alias.append((i+1)*0.5)
    return a[n+1]
}
for(local i=0;i<5;i++) {
    if(fixed_read(1)!=2.5 || growing_read(0)!=2.0 || growing_read(100)!=50.0)
        throw "array storage changed"
}
)sq"),"fixed inline array and aliased append past capacity");
        if(enabled) {
            auto *fn=closure(v,"fixed_read");
            auto *entry=fn && fn->_function->_jit ? fn->_function->_jit->_entry : nullptr;
            CHECK(entry && entry->_code.Entry() && !entry->_object_plan &&
                observe(v,"fixed_read").direct.successes && observe(v,"growing_read").direct.successes,
                "both fixed and growing arrays execute natively");
            if(entry && entry->_code.Entry()) {
                SQJitExecutionScope scope(ctx,v);
                auto enter=(SQJitNativeObjectFn)entry->_code.Entry();
                SQObjectPtr stack[MAX_FUNC_STACKSIZE],out;
                stack[0]=v->_roottable;
                const SQInteger indices[]={2,-1,3,4294967297LL,0};
                for(auto index:indices) {
                    stack[1]=index; out=(SQInteger)77;
                    SQInteger status=enter(stack,&out,fn);
                    if(index==0 || index==2) {
                        CHECK(status==SQ_JIT_NATIVE_RETURNED && sq_type(out)==OT_FLOAT &&
                            _float(out)==(index?3.75:1.25),"fixed array survives a guard retry");
                    } else {
                        CHECK(status==SQ_JIT_NATIVE_GUARD_FAILED && sq_type(out)==OT_INTEGER &&
                            _integer(out)==77,"fixed array validates the full index and preserves output");
                    }
                }
            }
        }
        CHECK(run(v,R"sq(
function row_cells(row,col) {
    local a=[3,5,7],b=[11,13,17]
    local current=row?b:a
    current[col]=current[col]+1
    return a[0]+b[2]+current[col]
}
for(local i=0;i<4;i++) {
    if(row_cells(1,0)!=32 || row_cells(0,2)!=28 || row_cells(1,2)!=39) throw "row selection"
}
)sq"),"two adjacent arrays use distinct row and column bounds");
        if(enabled) {
            auto *p=plan(v,"row_cells");
            bool packed=false;
            if(p) for(SQInteger ip=0; ip<p->Lowered()->_ninstructions; ++ip) {
                const auto &op=p->Lowered()->_instructions[ip];
                if(op.op==SQJIT_OP_CELL_SET && op._arg3==6) packed=true;
            }
            CHECK(packed && observe(v,"row_cells").direct.successes>0,"indexed store spans both private rows");
            if(packed) {
                SQJitExecutionScope scope(ctx,v);
                SQObjectPtr stack[MAX_FUNC_STACKSIZE],out;
                stack[0]=v->_roottable;
                const SQInteger misses[]={-1,3,4294967297LL,std::numeric_limits<SQInteger>::min(),
                    std::numeric_limits<SQInteger>::max()};
                for(SQInteger row:{0,1}) for(SQInteger col:misses) {
                    stack[1]=row; stack[2]=col; out=(SQInteger)123;
                    CHECK(sqjit_object_plan_entry(stack,&out,closure(v,"row_cells"))==SQ_JIT_NATIVE_GUARD_FAILED &&
                        sq_type(out)==OT_INTEGER && _integer(out)==123,"invalid column cannot cross into another row");
                }
            }
        }
        CHECK(run(v,R"sq(
function guarded_catch(n) {
    local x=0
    try { throw n+29 } catch(e) { x=e+3 }
    return x/n
}
if(guarded_catch(4)!=9) throw "catch result"
)sq"),"warm catch with subsequent arithmetic guard");
        if(enabled && plan(v,"guarded_catch")) {
            SQJitExecutionScope scope(ctx,v);
            SQObjectPtr stack[MAX_FUNC_STACKSIZE],out((SQInteger)456);
            stack[0]=v->_roottable; stack[1]=(SQInteger)0;
            auto *fn=closure(v,"guarded_catch");
            v->_lasterror=(SQInteger)789;
            CHECK(sqjit_object_plan_entry(stack,&out,fn)==SQ_JIT_NATIVE_GUARD_FAILED &&
                _integer(v->_lasterror)==789 && _integer(out)==456,"late guard leaves error and result untouched");
            stack[1]=(SQInteger)4;
            sq_notifyallexceptions(v,SQTrue);
            CHECK(sqjit_object_plan_entry(stack,&out,fn)==SQ_JIT_NATIVE_GUARD_FAILED &&
                _integer(v->_lasterror)==789,"host notifications require VM dispatch");
            sq_notifyallexceptions(v,SQFalse);
            v->_lasterror=v->_roottable;
            CHECK(sqjit_object_plan_entry(stack,&out,fn)==SQ_JIT_NATIVE_GUARD_FAILED &&
                sq_type(v->_lasterror)==OT_TABLE,"managed prior error retains its release point");
            v->_lasterror.Null();
            CHECK(sqjit_object_plan_entry(stack,&out,fn)==SQ_JIT_NATIVE_RETURNED &&
                _integer(v->_lasterror)==33 && _integer(out)==9,"successful catch publishes both values");
        } else CHECK(!enabled,"catch with a late guard must compile");
        CHECK(run(v,R"sq(
function select_fold(n) {
    local a=[n,2,1]
    local keep=function(i,x) { return i<x }
    local add=function(x,y) { return x*10+y }
    local b=a.filter(keep)
    local s=b.reduce(add,3)
    return s
}
function empty_fold(n) {
    local a=array(4,n)
    local keep=function(i,x) { return false }
    local add=function(x,y) { return x+y }
    local b=a.filter(keep)
    local s=b.reduce(add,37)
    return s
}
function map_fold(n) {
    local a=array(3,n)
    local f=function(x) { x=x+2; return -x }
    local add=function(x,y) { return x+y }
    local b=a.map(f)
    local s=b.reduce(add,5)
    return s+a[0]
}
function saved_array(n) {
    local a=array(3,n)
    local f=function(x) { return x+1 }
    local add=function(x,y) { return x+y }
    local b=a.map(f)
    local s=b.reduce(add,2)
    return s+b[1]
}
function callback_order(n) {
    local a=array(3,n)
    local log=0
    local f=function(x) { log=log*10+1; return x }
    local add=function(x,y) { log=log*10+2; return x+y }
    local b=a.map(f)
    local s=b.reduce(add,0)
    return log+s
}
function stray_closure(n) {
    local a=array(3,n)
    local other=function() { return 9 }
    local sum=function(x,y) { return x+y }
    local s=a.reduce(sum,2)
    if(other==0) return -1
    return s
}
function seeded_only(n) {
    local a=array(4,n)
    local sum=function(x,y) { return x+y }
    local s=a.reduce(sum,7)
    return s
}
function indexed_map(n) {
    local a=array(4,n)
    local f=function(x,i) { return x+i }
    local sum=function(x,y) { return x+y }
    local b=a.map(f)
    local s=b.reduce(sum,1)
    return s
}
function no_seed(n) {
    local a=array(3,n)
    local keep=function(i,x) { return false }
    local sum=function(x,y) { return x+y }
    local b=a.filter(keep)
    local s=b.reduce(sum)
    return s
}
function division_fold(n) {
    local a=array(2,n)
    local div=function(x,y) { return x/y }
    local s=a.reduce(div,72)
    return s
}
for(local i=0;i<3;i++) {
    if(select_fold(4)!=342 || select_fold(-2)!=32 || empty_fold(9)!=37) throw "seed or filter order"
    if(map_fold(6)!=-13 || saved_array(5)!=26 || callback_order(4)!=111234) throw "array callback effects"
    if(stray_closure(8)!=26) throw "unrelated closure must remain callable"
    if(seeded_only(5)!=27 || indexed_map(3)!=19 || no_seed(7)!=null) throw "callback arity and seed"
    if(division_fold(3)!=8) throw "divide callback"
    local caught=false
    try { division_fold(0) } catch(e) { caught=true }
    if(!caught) throw "callback error was suppressed"
}
)sq"),"filter indices, empty selections, map arguments and observable intermediates");
        if(enabled) {
            for(const char *name:{"select_fold","empty_fold","map_fold","seeded_only"}) {
                CHECK(plan(v,name) && observe(v,name).frame.successes,"private callback chain executes natively");
            }
            CHECK(!plan(v,"saved_array") && !plan(v,"callback_order"),"keep intermediate arrays and ordered effects");
            CHECK(!plan(v,"indexed_map") && !plan(v,"no_seed") && !plan(v,"division_fold"),
                "unsupported callback signatures, unseeded reductions and exceptions stay in the VM");
            // Simulate a callback body falling off its end. Only the compiler
            // sees this fixture, and the original function is restored before
            // any further script runs.
            auto *fold=closure(v,"seeded_only");
            auto *parent=fold->_function;
            SQObjectPtr original=parent->_functions[0];
            auto *child=SQFunctionProto::Create(v->_sharedstate,1,0,3,0,0,0,0,0);
            child->_stacksize=3; child->_bgenerator=false; child->_varparams=0;
            child->_instructions[0]=SQInstruction(_OP_LINE);
            parent->_functions[0]=child;
            SQObjectPtr inputs[2]={v->_roottable,SQObjectPtr((SQInteger)4)};
            SQJitObjectPlan missing_return;
            CHECK(!missing_return.BuildExpanded(parent,inputs,fold),"a callback needs an explicit value return");
            parent->_functions[0]=original;
            auto *fn=closure(v,"array_higher_order_kernel");
            auto *delegates=_table(v->_sharedstate->_array_default_delegate);
            for(const char *name:{"filter","map","reduce"}) {
                SQObjectPtr key=SQString::Create(v->_sharedstate,name), original;
                SQObjectPtr stack[MAX_FUNC_STACKSIZE], out((SQInteger)123);
                stack[0]=v->_roottable; stack[1]=(SQInteger)5;
                CHECK(delegates->Get(key,original) && delegates->Set(key,SQObjectPtr(fn)),"replace array delegate");
                if(plan(v,"array_higher_order_kernel"))
                    CHECK(sqjit_object_plan_entry(stack,&out,fn)==SQ_JIT_NATIVE_GUARD_FAILED &&
                        sq_type(out)==OT_INTEGER && _integer(out)==123,"rebound callback delegate rejects before publication");
                CHECK(delegates->Set(key,original),"restore array delegate");
                if(plan(v,"array_higher_order_kernel"))
                    CHECK(sqjit_object_plan_entry(stack,&out,fn)==SQ_JIT_NATIVE_RETURNED,"restored delegate allows native calls");
            }
        }
        // A native inner loop stops adding interpreted jumps to its parent's
        // call count. A hot backedge should still promote this two-call kernel.
        ctx.threshold=1000;
        CHECK(run(v,R"sq(
function multi_entry(n) {
    local a=[0.5,1.5,2.5,3.5], sum=0.0
    for(local i=0;i<n;i++) sum+=a[i%4]
    return sum
}
for(local j=0;j<5;j++) if(multi_entry(400)!=800.0) throw "multi-entry loop"
)sq"),"warm the same loop over several invocations");
        if(enabled) {
            auto *jit=closure(v,"multi_entry")->_function->_jit;
            CHECK(jit && jit->_first_loop.has_succeeded && jit->_loop_backedge_count<999 &&
                jit->_entry && observe(v,"multi_entry").direct.successes>0,
                "header visits can promote a hot function even with fewer than threshold-1 backedges");
        }
        CHECK(run(v,R"sq(
function hot_step(x,y) { return x*0.5+y }
function loop_only(n) {
    local x=0.0
    for(local i=0;i<n;i++) x=hot_step(x,i%7)
    return x
}
for(local j=0;j<6;j++) if(loop_only(2000)<=0.0) throw "native loop warmup"
)sq"),"warm a floating point loop inside a constant initializer and return");
        if(enabled) {
            auto *jit=closure(v,"loop_only")->_function->_jit;
            CHECK(jit && jit->_first_loop.has_succeeded && !jit->_entry,
                "early promotion preserves a native loop covering the entire body");
            auto *fn=closure(v,"loop_only");
            auto *p=fn->_function;
            if(jit && jit->_first_loop.code.Entry()) {
                auto &loop=jit->_first_loop;
                const auto &prep=p->_instructions[loop.header+1];
                CHECK(prep.op==_OP_PREPCALLK && prep._arg2==0 && prep._arg3==5,
                    "loop fixture retains its root receiver slot");
                if(prep.op==_OP_PREPCALLK && prep._arg3==5) {
                    auto entry=(SQJitNativeLoopFn)loop.code.Entry();
                    for(int mode=0; mode<3; ++mode) {
                        std::vector<SQObjectPtr> frame(p->_stacksize);
                        frame[0]=v->_roottable;
                        frame[1]=SQInteger(7);
                        frame[2]=SQFloat(0);
                        frame[3]=SQInteger(0);
                        if(mode==1) frame[5]=frame[0];
                        if(mode==2) frame[5]=SQTable::Create(v->_sharedstate,0);
                        auto owner=_rawval(frame[5]);
                        SQInteger next=loop.header;
                        SQJitExecutionScope scope(ctx,v);
                        auto status=entry(frame.data(),&next,fn);
                        if(mode==2) {
                            CHECK(status==SQ_JIT_NATIVE_GUARD_FAILED && next==loop.header &&
                                _float(frame[2])==0 && _integer(frame[3])==0 && _rawval(frame[5])==owner,
                                "unrelated receiver owner rejects before loop effects");
                        } else {
                            CHECK(status==SQ_JIT_NATIVE_RETURNED && next==loop.exit &&
                                sq_type(frame[2])==OT_FLOAT && _float(frame[2])==10.03125 &&
                                _rawval(frame[5])==owner,
                                "empty and identical receiver slots allow native loop re-entry");
                        }
                    }
                }
            }
        }
        CHECK(run(v,R"sq(
function local_buffer(n) {
    local a=array(64,0)
    for(local i=0;i<n;i++) a[i&63]=i
    return a[63]+a[0]
}
if(local_buffer(2000)!=3967) throw "buffer warmup"
)sq"),"heat the counted loop");
        CHECK(!plan(v,"local_buffer"),"no premature whole-function compilation");
        CHECK(run(v,"if(local_buffer(64)!=63) throw \"buffer promotion\";"),"promote on re-entry");
        if(enabled) CHECK(plan(v,"local_buffer") && observe(v,"local_buffer").frame.successes,
            "observed backedges qualify a private array for native compilation");
        CHECK(run(v,R"sq(
class HotBox { value=0; constructor(x) { value=x } }
function late_class(n) {
    local b=HotBox(n)
    local x=0
    for(local i=0;i<n;i++) x+=i
    return b.value+x
}
if(late_class(2000)!=2001000) throw "class warmup"
HotBox=class { value=0; constructor(x) { value=x+1 } }
if(late_class(3)!=7) throw "first construction must lock the new class"
)sq"),"rebind a hot constructor before promotion");
        if(enabled) CHECK(!plan(v,"late_class") && closure(v,"late_class")->_function->_jit->_fail_count==1,
            "an unlocked replacement defers promotion");
        CHECK(run(v,"if(late_class(4)!=11) throw \"class retry\";"),"retry after class lock");
        if(enabled) CHECK(plan(v,"late_class") && observe(v,"late_class").frame.successes,
            "an interpreted first construction allows promotion on the next call");
        CHECK(run(v,R"sq(
local saved=array
array=function(size,zero) { local a=saved(size,zero);a[63]=37;return a }
if(local_buffer(1)!=37) throw "rebound constructor"
array=saved
)sq"),"private array constructor rebinding invalidates the plan");
#endif
        sq_close(v);
    }
    return failures?1:0;
}
