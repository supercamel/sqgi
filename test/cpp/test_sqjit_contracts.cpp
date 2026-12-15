#include "sqpcheader.h"
#include "sqvm.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqtable.h"
#include "sqarray.h"
#include "sqstring.h"
#include "sqclass.h"
#include <algorithm>
#include <vector>
#include "jit/sqjit.h"
#include "jit/sqjit_context.h"
#include "jit/sqjit_policy.h"
#include "jit/sqjit_specialize.h"
#include "jit/sqjit_diagnostics.h"
#include "jit/sqjit_observe.h"
#include "jit/sqjit_write_log.h"
#include "jit/sqjit_platform.h"
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
#include "jit/sqjit_dispatch.h"
#endif
#if SQJIT_HAS_EXTERNAL_NATIVE
#include "jit/sqjit_backend_aarch64_emit.h"
#endif
#include <stdio.h>
#include <limits>
#include <string>
#include <type_traits>

#define CHECK(cond, msg) do { if(!(cond)) { fprintf(stderr, "FAIL: %s\n", msg); ++rc; } } while(0)
static_assert(!std::is_copy_constructible<SQJitCode>::value, "code mappings have one owner");
static_assert(!std::is_copy_constructible<SQJitNative>::value, "native artifacts have one owner");
static_assert(!std::is_copy_constructible<SQJitProto>::value, "proto artifacts have one owner");

static bool run(SQVM *v, const SQChar *source)
{
    SQInteger top = sq_gettop(v);
    bool ok = SQ_SUCCEEDED(sq_compilebuffer(v, source, scstrlen(source), _SC("jit-contracts"), SQTrue));
    if(ok) {
        sq_pushroottable(v);
        ok = SQ_SUCCEEDED(sq_call(v, 1, SQFalse, SQTrue));
    }
    if(!ok) {
        sq_getlasterror(v);
        const SQChar *error = NULL;
        if(SQ_SUCCEEDED(sq_getstring(v, -1, &error))) scprintf(_SC("script failure: %s\n"), error);
    }
    sq_settop(v, top);
    return ok;
}

static SQFunctionProto *proto(SQVM *v, const SQChar *name)
{
    sq_pushroottable(v);
    sq_pushstring(v, name, -1);
    SQFunctionProto *p = NULL;
    if(SQ_SUCCEEDED(sq_get(v, -2))) {
        HSQOBJECT obj;
        sq_getstackobj(v, -1, &obj);
        if(sq_type(obj) == OT_CLOSURE) p = _closure(obj)->_function;
        sq_pop(v, 1);
    }
    sq_pop(v, 1);
    return p;
}

static bool entry_guard_tests_ran = false;
static bool receiver_publication_tests_ran = false;
#if SQJIT_HAS_EXTERNAL_NATIVE
// Entry guard copies follow the final epilogue and branch back to the loop.
// Count only that executed entry section, not unreachable original guard bytes.
static int entry_guard_calls(SQFunctionProto *p)
{
    if(!p || !p->_jit || !p->_jit->_first_loop.code.Entry()) return -1;
    const SQJitCode &code = p->_jit->_first_loop.code;
    const uint32_t *words = (const uint32_t *)code.Entry();
    SQInteger count = code.MappedSize()/4, end=0, last_return=-1;
    for(SQInteger n=0;n<count;++n) {
        if(words[n]) end=n+1;
        if(words[n]==0xd65f03c0u) last_return=n;
    }
    if(last_return<0 || end<=last_return+1) return 0;
    if((words[end-1]&0xfc000000u)!=0x14000000u) return -1;
    int calls=0;
    for(SQInteger n=last_return+1;n<end;++n) if(words[n]==0xd63f0200u) ++calls;
    return calls;
}
#endif

#if SQJIT_HAS_EXTERNAL_NATIVE
struct ReceiverPublicationResult { int releases; SQInteger sum_seen; };
struct ReceiverPublicationWitness { ReceiverPublicationResult *result; SQObjectPtr *frame; };
static SQInteger receiver_publication_release(SQUserPointer pointer, SQInteger)
{
    ReceiverPublicationWitness *w = (ReceiverPublicationWitness *)pointer;
    ++w->result->releases;
    w->result->sum_seen = _integer(w->frame[3]);
    return 0;
}
static void receiver_publication_tests(SQVM *v, SQFunctionProto *p, int &rc)
{
    receiver_publication_tests_ran = true;
    SQObjectPtr closure, leaf;
    _table(v->_roottable)->Get(SQObjectPtr(SQString::Create(v->_sharedstate,_SC("guard_parameter"))),closure);
    _table(v->_roottable)->Get(SQObjectPtr(SQString::Create(v->_sharedstate,_SC("guard_replacement"))),leaf);
    bool shape = p && p->_jit && p->_jit->_first_loop.code.Entry() && p->_stacksize>6 &&
        p->_instructions[6].op==_OP_DMOVE && p->_instructions[6]._arg0==5 &&
        p->_instructions[6]._arg1==0 && p->_instructions[6]._arg2==6 && p->_instructions[6]._arg3==4 &&
        p->_instructions[7].op==_OP_CALL && p->_instructions[7]._arg0==5 && p->_instructions[7]._arg1==2 &&
        p->_instructions[7]._arg2==5;
    CHECK(shape,"publication witness targets the actual receiver/result and argument registers");
    if(!shape) return;
    SQJitContext &ctx=sqjit_context(v->_sharedstate);
    SQJitWriteLog *previous=ctx.active_logs;
    for(int mode=0;mode<4;++mode) {
        std::vector<SQObjectPtr> frame((size_t)p->_stacksize);
        frame[0]=v->_roottable;frame[1]=SQInteger(7);frame[2]=leaf;
        frame[3]=SQInteger(0);frame[4]=SQInteger(0);frame[5]=SQInteger(99);
        ReceiverPublicationResult result={0,-1};SQObjectPtr owner,weak;
        if(mode) {
            ReceiverPublicationWitness *w=(ReceiverPublicationWitness *)sq_newuserdata(v,sizeof(ReceiverPublicationWitness));
            w->result=&result;w->frame=frame.data();sq_setreleasehook(v,-1,receiver_publication_release);
            frame[5]=v->GetUp(-1);sq_pop(v,1);
            weak=SQObjectPtr(_refcounted(frame[5])->GetWeakRef(OT_USERDATA));
            if(mode==2) owner=frame[5];
        }
        {
            SQJitWriteLog parent(1000,sq_vm_malloc,mode==3 ? &ctx : NULL);
            SQJitWriteLog ancestor(1000,sq_vm_malloc,mode==3 ? &ctx : NULL);
            if(mode==3) CHECK(parent.RetainValue(frame[5]) && ancestor.RetainValue(frame[5]),
                "two ancestor pins do not authorize deferred receiver releases");
            SQInteger next=p->_jit->_first_loop.header,status;
            { SQJitExecutionScope scope(ctx,v);
              status=((SQJitNativeLoopFn)p->_jit->_first_loop.code.Entry())(frame.data(),&next,_closure(closure)); }
            if(!mode) {
                CHECK(status==SQ_JIT_NATIVE_RETURNED && _integer(frame[3])==35 && _integer(frame[4])==7 &&
                    next==p->_jit->_first_loop.exit,"non-owning receiver temporary retains actual native execution");
            }
            else {
                CHECK(status==SQ_JIT_NATIVE_GUARD_FAILED && next==p->_jit->_first_loop.header,
                    "owning receiver destination rejects at native entry");
                CHECK(result.releases==0 && sq_type(frame[5])==OT_USERDATA &&
                    _integer(frame[3])==0 && _integer(frame[4])==0,
                    "receiver guard leaves all publications and release hooks untouched");
                CHECK(sq_type(_weakref(weak)->_obj)==OT_USERDATA,
                    "rejected receiver stays alive until its caller executes the original move");
            }
            if(mode==3) CHECK(ctx.active_logs==&ancestor,"receiver guard restores ancestor journal context");
            frame[5].Null();owner.Null();
        }
        if(mode) CHECK(result.releases==1 && result.sum_seen==0 && sq_type(_weakref(weak)->_obj)==OT_NULL,
            "caller cleanup releases once before any loop result publication");
        CHECK(ctx.active_logs==previous,"receiver witness restores prior journal state");
    }
}
#endif

static void entry_guard_tests(int &rc)
{
#if SQJIT_HAS_EXTERNAL_NATIVE
    entry_guard_tests_ran = true;
    SQVM *v = sq_open(64);
    SQJitContext &ctx = sqjit_context(v->_sharedstate);
    ctx.enabled = ctx.precise_exits = true; ctx.threshold = 1;
    ctx.trace = ctx.trace_stats = false; sqjit_observe_enable(v);
    CHECK(run(v,_SC(
        "function guard_marker(x) { return x } "
        "function guard_leaf(x) { return x+1; } "
        "function guard_replacement(x) { return x+2; } "
        // Keep the entry in the VM so the loop compiler must build and
        // check its own call guards, even with whole-function inlining.
        "function guard_pure(n) { local kind=typeof n; guard_marker(0); local sum=0; "
        "for(local i=0;i<n;i++) { sum+=guard_leaf(i); sum+=guard_leaf(i); } return guard_marker(sum); } "
        "for(local k=0;k<3;k++) if(guard_pure(37)!=1406) throw \"entry guard warmup\";"
    )), "warm repeated pure root call sites");
    SQFunctionProto *pure = proto(v,_SC("guard_pure"));
    SQJitObservation before={},after={};
    CHECK(pure && sqjit_observe_proto(pure,before) && before.loop.successes>0,
        "pure root fixture executes a native loop");
    CHECK(entry_guard_calls(pure)==1, "two equal call sites use one entry identity check");
    {
        SQObjectPtr key(SQString::Create(v->_sharedstate,_SC("guard_leaf"))),old,replacement;
        _table(v->_roottable)->Get(key,old);
        _table(v->_roottable)->Get(SQObjectPtr(SQString::Create(v->_sharedstate,_SC("guard_replacement"))),replacement);
        SQClosure *old_address=_closure(old);
        SQObjectPtr weak(old_address->GetWeakRef(OT_CLOSURE));
        old.Null();v->temp_reg.Null();
        CHECK(_table(v->_roottable)->Set(key,replacement), "replace the entry-guarded pure callee");
        CHECK(sq_type(_weakref(weak)->_obj)==OT_NULL, "entry guard retains only a weak pure-callee witness");
        std::vector<SQObjectPtr> copies;copies.reserve(64);bool reused=false;
        for(int n=0;n<64;++n) {
            copies.push_back(SQObjectPtr(_closure(replacement)->Clone()));
            if(_closure(copies.back())==old_address) {
                reused=true;
                CHECK(_table(v->_roottable)->Set(key,copies.back()), "publish recycled pure-callee address");
                break;
            }
        }
#ifndef __SANITIZE_ADDRESS__
        CHECK(reused,"release build exercises entry-guarded pure closure address reuse");
#endif
        CHECK(run(v,_SC("if(guard_pure(37)!=1480) throw \"entry lifetime replacement\";")),
            "entry guard rejects dead lifetime despite recycled callee address");
        CHECK(pure && sqjit_observe_proto(pure,after) && after.loop.guard_failures>before.loop.guard_failures,
            "pure closure replacement actually fails native entry identity");
    }
    CHECK(run(v,_SC(
        "function guard_parameter(n,fn) { guard_marker(0); local sum=0; "
        "for(local i=0;i<n;i++) sum+=fn(i); return guard_marker(sum); } "
        "for(local k=0;k<3;k++) if(guard_parameter(37,guard_replacement)!=740) throw \"parameter warmup\"; "
    )), "invariant parameter guard handles empty loops and rebound closures");
    SQFunctionProto *parameter=proto(v,_SC("guard_parameter"));
    if(parameter) {
        sqjit_observe_proto(parameter,after);
        if(!after.loop.successes || entry_guard_calls(parameter)!=1)
            fprintf(stderr,"parameter route: success=%lld entry_guards=%d ip=%lld reason=%s\n",
                (long long)after.loop.successes,entry_guard_calls(parameter),(long long)after.compilation.ip,
                after.compilation.reason ? after.compilation.reason : "-");
    }
    CHECK(parameter && sqjit_observe_proto(parameter,after) && after.loop.successes>0 && entry_guard_calls(parameter)==1,
        "fixed closure parameter executes with an entry check");
    receiver_publication_tests(v,parameter,rc);
    CHECK(run(v,_SC(
        "if(guard_parameter(0,17)!=0) throw \"empty invalid callee\"; "
        "if(guard_parameter(3,function(x){return x+7;})!=24) throw \"parameter rebound\"; "
        "guard_bias <- 100; local dependent=function(x){return this.guard_bias+x;}; "
        "if(guard_parameter(3,dependent)!=303) throw \"rebound callee uses receiver\";"
    )), "entry guards preserve empty and rebound parameter calls");
    CHECK(run(v,_SC(
        "guard_saved <- guard_leaf; "
        "function guard_mutation(n,t) { guard_marker(0); local sum=0; "
        "for(local i=0;i<n;i++) { sum+=guard_leaf(i); t.guard_leaf=0; sum+=guard_leaf(i); } return guard_marker(sum); } "
        "local dummy={guard_leaf=0}; for(local k=0;k<3;k++) if(guard_mutation(37,dummy)!=1480) throw \"mutation warmup\"; "
        "local caught=false; try { guard_mutation(1,this); } catch(e) { caught=true; } "
        "if(!caught || guard_leaf!=0) throw \"guard crossed aliased root mutation\"; guard_leaf=guard_saved; "
        "guard_counter <- 0; "
        "function guard_effectful(x) { guard_counter=x; return x+1; } "
        "function guard_effectful_parent(n) { guard_marker(0); local sum=0; "
        "for(local i=0;i<n;i++) sum+=guard_effectful(i); return guard_marker(sum); } "
        "for(local k=0;k<3;k++) if(guard_effectful_parent(37)!=703 || guard_counter!=36) throw \"effectful callee\";"
    )), "loop and inlined-callee effects preserve per-call identity and mutation order");
    for(const SQChar *name : {_SC("guard_mutation"),_SC("guard_effectful_parent")}) {
        SQFunctionProto *p=proto(v,name);
        CHECK(p && sqjit_observe_proto(p,after) && after.loop.successes>0,
            "effectful negative fixture actually executes native code");
        CHECK(entry_guard_calls(p)==0,"effectful region retains its in-loop guards");
    }
    CHECK(run(v,_SC(
        "function guard_mixed(n,fn) { guard_marker(0); local sum=0; "
        "for(local i=0;i<n;i++) { sum+=fn(i); sum+=guard_effectful(i); } return guard_marker(sum); } "
        "for(local k=0;k<3;k++) if(guard_mixed(37,guard_replacement)!=1443 || guard_counter!=36) throw \"late effectful callee\";"
    )), "later effectful call invalidates speculative scalar call preparation");
    SQFunctionProto *mixed=proto(v,_SC("guard_mixed"));
    CHECK(mixed && sqjit_observe_proto(mixed,after) && after.loop_compile_attempts>0 &&
        !after.loop_compilation.compiled && entry_guard_calls(mixed)==-1,
        "late effect proof failure restores the original unsupported-loop fallback");
    sq_close(v);
#endif
}

static bool loop_variant_tests_ran = false;

static SQInteger stub() { return 42; }
static void debug_hook(HSQUIRRELVM, SQInteger, const SQChar *, SQInteger, const SQChar *) {}

#if SQJIT_HAS_EXTERNAL_NATIVE
static SQVM *nested_loop_vm = NULL;
static bool nested_loop_active = false, nested_loop_ok = false;
// An injected mapped entry isolates executable-lifetime/reentry behavior. The
// nested alternate is compiled from real bytecode. This does not claim that
// ordinary compiled loops admit arbitrary callbacks.
static SQInteger nested_loop_entry(SQObjectPtr *stack,SQInteger *next,SQClosure *closure)
{
    if(nested_loop_active) return SQ_JIT_NATIVE_GUARD_FAILED;
    nested_loop_active = true;
    SQJitContext &ctx=sqjit_context(closure->_function->_sharedstate);
    SQVM *outer=ctx.active_vm;
    nested_loop_ok = run(nested_loop_vm,_SC("if(nested_mapping(7)!=17 || nested_root!=6) throw \"nested mapping\";")) &&
        ctx.active_vm==outer;
    nested_loop_active = false;
    // Model this fixture's completed outer loop before jumping to its exit.
    _table(outer->_roottable)->Set(SQObjectPtr(SQString::Create(outer->_sharedstate,_SC("nested_root"))),
        SQObjectPtr(_integer(stack[1])-1));
    *next=closure->_function->_jit->_first_loop.exit;
    return SQ_JIT_NATIVE_RETURNED;
}

static void nested_loop_mapping_test(int &rc)
{
    SQVM *v=sq_open(64);
    SQJitContext &ctx=sqjit_context(v->_sharedstate);
    ctx.enabled=ctx.precise_exits=true;ctx.threshold=1;
    ctx.trace=ctx.trace_stats=false;sqjit_observe_enable(v);
    CHECK(run(v,_SC("nested_root <- 0; function nested_mapping(n) { nested_root=0;"
        " for(local i=0;i<n;i++) nested_root=i; return 17; }")), "define nested mapping fixture");
    SQFunctionProto *p=proto(v,_SC("nested_mapping"));
    SQInteger start=-1,header=-1,end=-1,exit=-1;
    for(SQInteger ip=0;p && ip<p->_ninstructions;++ip)
        if(sqjit_backend_loop_find_region(p,ip,&start,&end,&exit)) { header=ip;break; }
    CHECK(p && !p->_jit && header>=0, "nested mapping fixture exposes an uncompiled loop region");
    if(!p || p->_jit || header<0) { sq_close(v);return; }
    void *storage=sq_vm_malloc(sizeof(SQJitProto));
    CHECK(storage, "allocate the nested mapping artifact");
    if(!storage) { sq_close(v);return; }
    SQJitProto *jit=p->_jit=new(storage) SQJitProto();
    jit->_eligibility=SQ_JIT_NEVER; // Force the real VM loop-entry ABI.
    jit->_first_loop.header=header;jit->_first_loop.exit=exit;jit->_first_loop.has_succeeded=true;
    SQJitA64Buffer code;code.size=0;
    // Preserve fp/lr across the callback; propagate its native status in x0.
    bool built=sqjit_a64_emit_u32(&code,0xA9BF7BFDu) && sqjit_a64_emit_u32(&code,0x910003FDu) &&
        sqjit_a64_emit_mov_imm_x(&code,16,(SQInteger)(intptr_t)nested_loop_entry) &&
        sqjit_a64_emit_blr_x16(&code) && sqjit_a64_emit_u32(&code,0xA8C17BFDu) &&
        sqjit_a64_emit_u32(&code,0xD65F03C0u) && jit->_first_loop.code.Install(code.bytes,code.size);
    CHECK(built, "install the primary executable mapping for the reentry witness");
    if(!built) { sq_close(v);return; }
    void *primary=jit->_first_loop.code.Entry();
    nested_loop_vm=sq_newthread(v,64);
    SQObjectPtr thread_owner=v->GetUp(-1);sq_pop(v,1);
    nested_loop_ok=false;
    CHECK(run(v,_SC("if(nested_mapping(5)!=17 || nested_root!=4) throw \"outer mapping\";")) && nested_loop_ok,
        "nested compilation returns through the still-live primary native mapping");
    CHECK(jit->_first_loop.code.Entry()==primary && jit->_first_loop.alternate_code.Entry() &&
        jit->_first_loop.alternate_attempted && !ctx.active_vm && !ctx.active_logs,
        "nested loop adaptation preserves both mappings and restores VM context");
    nested_loop_vm=NULL;thread_owner.Null();sq_close(v);
}
#endif

static void loop_variant_tests(int &rc)
{
#if SQJIT_HAS_EXTERNAL_NATIVE
    loop_variant_tests_ran = true;
    nested_loop_mapping_test(rc);
    for(bool reversed : {false,true}) {
        SQVM *v = sq_open(64);
        SQJitContext &ctx = sqjit_context(v->_sharedstate);
        ctx.enabled = ctx.precise_exits = true; ctx.threshold = 1;
        ctx.trace = ctx.trace_stats = false; sqjit_observe_enable(v);
        CHECK(run(v,_SC(
            "variant_root <- 0;"
            "class VariantLocal { value=0; function update(x) { value=x; return x; } }"
            "class VariantRoot { function update(x) { variant_root=x; return x; } }"
            "class VariantThird { value=0; function update(x) { value=x; return x+1; } }"
            "function variants(n,kind) { variant_root=0;"
            " local receiver=kind==0 ? VariantLocal() : (kind==1 ? VariantRoot() : VariantThird()),sum=0;"
            " for(local i=0;i<n;i++) sum=(sum+receiver.update((i*13+7)%997))%100003;"
            " return sum+(kind==1 ? variant_root : receiver.value); }")), "define independent receiver-history fixture");
        SQFunctionProto *p = proto(v,_SC("variants"));
        auto call_variant = [&](SQInteger kind, SQInteger extra) {
            SQInteger top=sq_gettop(v),actual=-1,expected=0,last=0;
            for(SQInteger i=0;i<37;++i) { last=(i*13+7)%997; expected=(expected+last+extra)%100003; }
            expected+=last;
            sq_pushroottable(v);sq_pushstring(v,_SC("variants"),-1);
            bool ok=SQ_SUCCEEDED(sq_get(v,-2));
            if(ok) {
                sq_pushroottable(v);sq_pushinteger(v,37);sq_pushinteger(v,kind);
                ok=SQ_SUCCEEDED(sq_call(v,3,SQTrue,SQFalse)) &&
                    SQ_SUCCEEDED(sq_getinteger(v,-1,&actual)) && actual==expected;
            }
            sq_settop(v,top);return ok;
        };
        for(int n=0;n<3;++n) CHECK(call_variant(reversed?1:0,0), "first receiver's loop result and stores");
        CHECK(p && p->_jit && p->_jit->_first_loop.code.Entry() && p->_jit->_first_loop.has_succeeded &&
            !p->_jit->_first_loop.alternate_code.Entry(), "first receiver executes one native loop mapping");
        if(!p || !p->_jit) { sq_close(v);continue; }
        SQJitProto *jit=p->_jit;void *primary=jit->_first_loop.code.Entry();
        for(int n=0;n<3;++n) CHECK(call_variant(reversed?0:1,0), "second receiver's loop result and stores");
        CHECK(jit->_first_loop.alternate_attempted && jit->_first_loop.alternate_code.Entry() &&
            jit->_first_loop.code.Entry()==primary, "second receiver installs an independent mapping without replacing the first");
        void *alternate=jit->_first_loop.alternate_code.Entry();
        SQJitObservation before={},after={};
        for(int n=0;n<12;++n) {
            sqjit_observe_proto(p,before);
            CHECK(call_variant(n%2,0), "alternating receiver results remain correct");
            CHECK(sqjit_observe_proto(p,after) && after.loop.successes>before.loop.successes,
                "each alternating receiver actually executes a native loop");
            CHECK(jit->_first_loop.code.Entry()==primary && jit->_first_loop.alternate_code.Entry()==alternate,
                "alternating histories retain both immutable mappings");
        }
        // Remove an inlined closure, then deliberately obtain a new closure at
        // its old allocator address. Pointer equality alone cannot identify a
        // method after its lifetime ends. ASan quarantine may prevent reuse.
        CHECK(run(v,_SC("variant_replacement <- function(x) { value=x; return x+1; };")),
            "prepare a replacement before releasing the guarded method");
        SQObjectPtr klass,key(SQString::Create(v->_sharedstate,_SC("update"))),old,replacement;
        _table(v->_roottable)->Get(SQObjectPtr(SQString::Create(v->_sharedstate,_SC("VariantLocal"))),klass);
        _table(v->_roottable)->Get(SQObjectPtr(SQString::Create(v->_sharedstate,_SC("variant_replacement"))),replacement);
        _class(klass)->Get(key,old);
        SQClosure *old_address=_closure(old);
        SQObjectPtr weak(old_address->GetWeakRef(OT_CLOSURE));
        old.Null();v->temp_reg.Null();
        std::vector<SQObjectPtr> copies;copies.reserve(64);
        CHECK(_class(klass)->NewSlot(v->_sharedstate,key,replacement,true), "replace the original inlined method");
        CHECK(sq_type(_weakref(weak)->_obj)==OT_NULL, "inlining does not keep a removed method alive");
        bool reused=false;
        for(int n=0;n<64;++n) {
            copies.push_back(SQObjectPtr(_closure(replacement)->Clone()));
            if(_closure(copies.back())==old_address) {
                reused=true;
                CHECK(_class(klass)->NewSlot(v->_sharedstate,key,copies.back(),true), "publish a closure reusing the old address");
                CHECK(call_variant(0,1), "reused closure address cannot authorize stale inlined code");
                break;
            }
        }
#ifndef __SANITIZE_ADDRESS__
        CHECK(reused, "release build exercises actual closure-address reuse");
#endif
        copies.clear();klass.Null();old.Null();replacement.Null();weak.Null();key.Null();
        SQInteger attempts=after.loop_compile_attempts;
        CHECK(call_variant(2,1), "third receiver falls back with its distinct method result");
        CHECK(run(v,_SC("VariantLocal.update<-function(x) { value=x; return x+1; };")), "replace a warmed receiver method");
        CHECK(call_variant(0,1), "method replacement cannot run the stale inlined method");
        CHECK(sqjit_observe_proto(p,after) && after.loop_compile_attempts==attempts &&
            jit->_first_loop.code.Entry()==primary && jit->_first_loop.alternate_code.Entry()==alternate,
            "unsupported third shapes and replacement do not cause unbounded compilation or mapping replacement");
        sq_close(v);
    }
#else
    (void)rc;
#endif
}

static void sort_callback_contracts(int &rc)
{
    std::vector<SQInteger> interpreter_calls;
    for(bool enabled : {false, true}) {
        SQVM *v = sq_open(128);
        SQJitContext &ctx = sqjit_context(v->_sharedstate);
        ctx.enabled = enabled;
        ctx.threshold = 1;
        sqjit_observe_enable(v);
        CHECK(run(v, _SC(R"SQ(
            function sort_by_score(a,b) { return a.score-b.score }
            for(local i=0; i<12; i++) {
                local x = [{score=4},{score=1},{score=3},{score=2}]
                x.sort(sort_by_score)
                for(local j=0;j<4;j++) if(x[j].score!=j+1) throw "native sort result"
            }
            local calls = []
            local oldroot = getroottable(), newroot = clone oldroot
            local replace = setroottable
            local seen = []
            local cmp = function(a,b) {
                seen.append(this == (calls.len()==0 ? oldroot : newroot))
                calls.append(a*10+b)
                if(calls.len()==1) replace(newroot)
                local inner = [2,1]
                inner.sort(function(x,y) { return (x-y)*1.0 })
                if(inner[0]!=1) throw "recursive sort"
                if("collectgarbage" in oldroot) oldroot.collectgarbage()
                return a-b
            }
            local x=[3,1,2]
            try { x.sort(cmp) } catch(e) { replace(oldroot); throw e }
            replace(oldroot)
            if(x[0]!=1 || x[1]!=2 || x[2]!=3) throw "callback result"
            foreach(s in seen) if(!s) throw "wrong root receiver"
            sort_callback_trace <- calls
            local booleans=[1,3,2], integers=clone booleans
            booleans.sort(function(a,b){ return a>b })
            integers.sort(function(a,b){ return a>b ? 1 : 0 })
            foreach(i,n in integers) if(booleans[i]!=n) throw "boolean comparator result"
            local bound={descending=-1}
            x.sort(function(a,b){ return this.descending*(a-b) }.bindenv(bound))
            if(x[0]!=3 || x[1]!=2 || x[2]!=1) throw "bound receiver"
            local err=null
            try { x.sort(function(a,b){throw "from callback"}) } catch(e) {err=e}
            if(err!="from callback") throw "string error"
            err=null
            try { x.sort(function(a,b){throw 22}) } catch(e) {err=e}
            if(err!="compare func failed") throw "non-string error"
            err=null
            local resizes=0
            try { x.sort(function(a,b){resizes++;x.append(0);return 0}) } catch(e) {err=e}
            if(err!="array resized during sort operation" || resizes!=1) throw "array resize"
            err=null
            try { x.sort(function(a,b){x.append(4);return {}}) } catch(e) {err=e}
            if(err!="numeric value expected as return value of the compare function") throw "result validation order"
        )SQ")), "sort callback arguments, collection, result conversions, effects and errors");
        SQObjectPtr trace;
        bool recorded = _table(v->_roottable)->Get(
            SQObjectPtr(SQString::Create(v->_sharedstate, _SC("sort_callback_trace"))), trace) &&
            sq_type(trace) == OT_ARRAY && _array(trace)->Size() > 0;
        CHECK(recorded, "record comparator arguments in call order");
        if(recorded) {
            std::vector<SQInteger> calls;
            for(SQInteger i = 0; i < _array(trace)->Size(); ++i)
                calls.push_back(_integer(_array(trace)->_values[i]));
            if(enabled) CHECK(calls == interpreter_calls, "comparator calls match the interpreter in count and order");
            else interpreter_calls = calls;
        }
        trace.Null();
#if SQJIT_HAS_X64_NATIVE
        if(enabled) {
            SQJitObservation calls = {};
            CHECK(sqjit_observe_proto(proto(v, _SC("sort_by_score")), calls) && calls.direct.successes > 0,
                "sorting objects exercises the compiled comparator through the callback frame");
        }
#endif
        sq_close(v);
    }
}

static void audit_correctness_regressions(int &rc)
{
    for(bool enabled : {false, true}) {
        SQVM *v = sq_open(1024);
        sq_enabledebuginfo(v, SQTrue);
        SQJitContext &ctx = sqjit_context(v->_sharedstate);
        ctx.enabled = enabled;
        ctx.threshold = 2;

        CHECK(run(v, _SC(
            // 1. Float NaN comparisons in proto and loop (<, <= must be false on NaN)
            "function cmp_lt(a, b) { if(a < b) return 1; return 0; }\n"
            "function cmp_le(a, b) { if(a <= b) return 1; return 0; }\n"
            "function nan_loop(x) {\n"
            "    local n = 0;\n"
            "    while(x < 10.0) {\n"
            "        n += 1;\n"
            "        if(n == 2) x = 0.0 / 0.0;\n"
            "        if(n > 5) return -1;\n"
            "    }\n"
            "    return n;\n"
            "}\n"
            "for(local i = 0; i < 6; i++) {\n"
            "    if(cmp_lt(1.0, 2.0) != 1 || cmp_lt(2.0, 1.0) != 0) throw \"cmp_lt\";\n"
            "    if(cmp_le(1.0, 1.0) != 1 || cmp_le(2.0, 1.0) != 0) throw \"cmp_le\";\n"
            "    if(nan_loop(1.0) != 2) throw \"nan_loop\";\n"
            "}\n"
            "local nan = 0.0 / 0.0;\n"
            "if(cmp_lt(nan, 1.0) != 0 || cmp_lt(1.0, nan) != 0) throw \"nan_lt\";\n"
            "if(cmp_le(nan, 1.0) != 0 || cmp_le(1.0, nan) != 0) throw \"nan_le\";\n"

            // 2. Discarded post-increment (_OP_PINCL with arg0 == 0xFF) in proto
            "function discarded_pincl(n) {\n"
            "    local x = n;\n"
            "    x++;\n"
            "    x++;\n"
            "    return x;\n"
            "}\n"
            "for(local i = 0; i < 6; i++) {\n"
            "    if(discarded_pincl(i) != i + 2) throw \"discarded_pincl\";\n"
            "}\n"

            // 3. Delayed integer constant across branch and loop exit
            "function delayed_const_branch(c, x) {\n"
            "    local a = 0;\n"
            "    local b = 0;\n"
            "    if(c) { a = 5; b = x + a; }\n"
            "    else { a = 10; b = x; }\n"
            "    return a * 100 + b;\n"
            "}\n"
            "function delayed_const_loop(n) {\n"
            "    local a = 0;\n"
            "    local b = 0;\n"
            "    for(local i = 0; i < n; i++) { a = 5; b = i + a; }\n"
            "    return a * 100 + b;\n"
            "}\n"
            "for(local i = 0; i < 6; i++) {\n"
            "    if(delayed_const_branch(1, 3) != 508) throw \"delayed_const_branch_t\";\n"
            "    if(delayed_const_branch(0, 3) != 1003) throw \"delayed_const_branch_f\";\n"
            "    if(delayed_const_loop(4) != 508) throw \"delayed_const_loop\";\n"
            "}\n"

            // 4. Conditional write in loop (x not live-out, must preload 42)
            "function cond_write_loop(n) {\n"
            "    local x = 42;\n"
            "    local s = 0;\n"
            "    for(local i = 0; i < n; i++) {\n"
            "        if(i == 3) x = 10;\n"
            "        s += x;\n"
            "    }\n"
            "    return s;\n"
            "}\n"
            "for(local i = 0; i < 6; i++) {\n"
            "    if(cond_write_loop(5) != 146) throw \"cond_write_loop\";\n"
            "}\n"

            // 5. Parameter reassigned to new array then guard failure
            "function param_new_array_deopt(a, x) {\n"
            "    local orig = a;\n"
            "    a = [1, 2];\n"
            "    return orig + a[0] + x;\n"
            "}\n"
            "for(local i = 0; i < 6; i++) {\n"
            "    if(param_new_array_deopt(10, 5) != 16) throw \"param_new_array_warm\";\n"
            "}\n"
            "if(param_new_array_deopt(10, 2.5) != 13.5) throw \"param_new_array_deopt\";\n"

            // 6. INT64_MIN / -1 must raise integer overflow in both proto and loop
            "function div_proto(a, b) { return a / b; }\n"
            "function div_loop(a, b, n) { local r = 0; for(local i = 0; i < n; i++) r = a / b; return r; }\n"
            "for(local i = 0; i < 6; i++) {\n"
            "    if(div_proto(10, 2) != 5 || div_loop(10, 2, 3) != 5) throw \"div_warm\";\n"
            "}\n"
            "local imin = -9223372036854775807 - 1;\n"
            "local c1 = false; try { div_proto(imin, -1); } catch(e) { c1 = true; }\n"
            "local c2 = false; try { div_loop(imin, -1, 2); } catch(e) { c2 = true; }\n"
            "if(!c1 || !c2) throw \"int64_min_div_minus1\";\n"
        )), enabled ? "audit correctness regressions (JIT)" : "audit correctness regressions (interpreter)");
        sq_close(v);
    }
}

#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
static void check_native_bitwise(SQVM *v, SQVM *interpreter, int &rc)
{
    const SQChar *source = _SC(R"(
        function bit_and(x,y) { return x & y }
        function bit_or(x,y)  { return x | y }
        function bit_xor(x,y) { return x ^ y }
        function bit_shl(x,y) { return x << y }
        function bit_sar(x,y) { return x >> y }
        function bit_shr(x,y) { return x >>> y }
        function bit_not(x)   { return ~x }
        function bit_mask(x)  { return ((x ^ 3988292384) & 4294967295) | 4294967296 }
        function bit_live(x) {
            local mask = 0x100000001
            local bits = x ^ mask
            return bits - mask
        }
        function bit_counts(x) { return ((x << 65) ^ (x >> 64)) | (x >>> -1) }
        function bit_join(x,y,take) {
            local shift = 65
            if(take) shift = y
            return x << shift
        }
        function bit_linear(x,n=0) {
            for(local i=0; i<n; ++i)
                x = ~((x << 3) ^ (x >>> 61)) | (i & 31)
            return x
        }
        function bit_loop(x,n=0) {
            for(local i=0; i<n; i++) {
                if(i & 1) x = (x << 1) ^ -1
                else x = (x >>> 1) | 4294967296
            }
            return x
        }
        bit_results <- []
        foreach(x in [0, -1, 4294967295, 4294967296, 0x8000000000000000, 0x7fffffffffffffff]) {
            foreach(y in [-65, -1, 0, 1, 31, 32, 63, 64, 65, 129, 0x100000001]) {
                foreach(f in [bit_and, bit_or, bit_xor, bit_shl, bit_sar, bit_shr])
                    bit_results.append(f(x,y))
                bit_results.append(bit_join(x,y,true))
                bit_results.append(bit_join(x,y,false))
            }
            bit_results.append(bit_not(x))
            bit_results.append(bit_mask(x))
            bit_results.append(bit_counts(x))
            bit_results.append(bit_live(x))
            foreach(n in [0, 1, 2, 64]) {
                bit_results.append(bit_loop(x,n))
                bit_results.append(bit_linear(x,n))
            }
        }
        foreach(bad in [false, 1.5, "1"]) {
            local errors = 0
            try { bit_shl(1,bad) } catch(e) { errors++ }
            try { bit_xor(bad,1) } catch(e) { errors++ }
            try { bit_not(bad) } catch(e) { errors++ }
            if(errors != 3) throw "expected bitwise type error"
        }
    )");
    if(!run(interpreter, source) || !run(v, source)) {
        CHECK(false, "execute integer operations in the interpreter and native backend");
        return;
    }
    SQObjectPtr actual, expected;
    if(!_table(v->_roottable)->Get(SQObjectPtr(SQString::Create(v->_sharedstate, _SC("bit_results"))), actual) ||
       !_table(interpreter->_roottable)->Get(SQObjectPtr(SQString::Create(interpreter->_sharedstate, _SC("bit_results"))), expected)) {
        CHECK(false, "read both sets of bitwise results");
        return;
    }
    const SQInteger count = _array(expected)->Size();
    CHECK(count == 6 * (11 * 8 + 12) && _array(actual)->Size() == count, "all bitwise inputs were exercised");
    for(SQInteger i = 0; i < count && i < _array(actual)->Size(); ++i) {
        const auto &a = _array(actual)->_values[i], &e = _array(expected)->_values[i];
        CHECK(sq_type(a) == OT_INTEGER && sq_type(e) == OT_INTEGER && _integer(a) == _integer(e),
            "native bitwise value and type match the interpreter");
    }
    const auto backend = SQJIT_HAS_X64_NATIVE ? SQ_JIT_BACKEND_X64 : SQ_JIT_BACKEND_AARCH64;
    for(auto name : {_SC("bit_and"), _SC("bit_or"), _SC("bit_xor"), _SC("bit_shl"),
            _SC("bit_sar"), _SC("bit_shr"), _SC("bit_not"), _SC("bit_mask"),
            _SC("bit_counts"), _SC("bit_live"), _SC("bit_join")}) {
        SQJitObservation obs = {};
        CHECK(sqjit_observe_proto(proto(v, name), obs) && obs.compilation.backend == backend &&
            obs.frame.successes + obs.direct.successes > 0, "bitwise function executed native code");
    }
    SQJitObservation loop = {};
    CHECK(sqjit_observe_proto(proto(v, _SC("bit_linear")), loop) && loop.loop.successes > 0,
        "straight-line bitwise loop used native loop entry");
    CHECK(sqjit_observe_proto(proto(v, _SC("bit_loop")), loop) && loop.loop.successes > 0,
        "bitwise loop executed through the native loop entry");
}
#endif

#if SQJIT_HAS_EXTERNAL_NATIVE
static void check_arm_register_loop(SQVM *v, int &rc)
{
    auto &ctx = sqjit_context(v->_sharedstate);
    const SQInteger threshold = ctx.threshold;
    ctx.threshold = 4;
    CHECK(run(v, _SC(R"(
        function copy_values(a,b,n,start=0) {
            local out=0
            while(start<n) b[out++]=a[start++]
            return out
        }
        local a=[2,3,4], b=array(3,0)
        for(local i=0;i<12;++i)
            if(copy_values(a,b,3)!=3 || b[0]!=2 || b[2]!=4) throw "post-increment copy"
    )")), "post-increment inside a short array copy preserves both indices");
    auto *copy = proto(v, _SC("copy_values"));
    SQJitObservation copies = {};
    CHECK(copy && copy->_jit && !copy->_jit->_short_counted_headers.empty() &&
        sqjit_observe_proto(copy, copies) && copies.loop_compile_attempts == 0,
        "defer short loops with a single increment inside an indexed expression");
    CHECK(run(v, _SC("local a=array(64,17), b=array(64,0); "
        "if(copy_values(a,b,64)!=64 || b[63]!=17) throw \"long copy\";")) &&
        sqjit_observe_proto(copy, copies) && copies.loop.successes > 0,
        "a later long copy still enters native code");
    CHECK(run(v, _SC(R"(
        function sweep_values(a,n,start=0) {
            for(local i=start; i<n; ++i) a[i]=i+1
        }
        function rotate_values(a,n,start=0) {
            for(local i=start; i<n; ++i) a[i % 8]=i+1
        }
        local a=array(4096,0)
        sweep_values(a,4096)
        if(a[0]!=1 || a[3071]!=3072 || a[3072]!=3073 || a[4095]!=4096) throw "sweep boundary"
        rotate_values(a,4096)
        if(a[0]!=4089 || a[7]!=4096) throw "rotating writes"
        sweep_values(a,16)
        if(a[0]!=1 || a[7]!=8 || a[15]!=16) throw "later short sweep"
    )")), "streaming and repeated array writes preserve the full range");
    auto *sweep = proto(v, _SC("sweep_values")), *rotate = proto(v, _SC("rotate_values"));
    SQJitObservation stores = {};
    CHECK(sweep && sweep->_jit && !sweep->_jit->_streaming_store_headers.empty() &&
        sqjit_observe_proto(sweep, stores) && stores.loop.successes >= 2,
        "the large sweep still executes its tail and a later short invocation natively");
    CHECK(rotate && rotate->_jit && rotate->_jit->_streaming_store_headers.empty() &&
        sqjit_observe_proto(rotate, stores) && stores.loop.successes > 0,
        "repeated keys do not defer entry for long ranges");
    CHECK(!SQJitProto::LongStoreRange(SQObjectPtr(SQInteger(1)), SQObjectPtr(SQInteger(1025))) &&
        SQJitProto::LongStoreRange(SQObjectPtr(std::numeric_limits<SQInteger>::min()),
            SQObjectPtr(std::numeric_limits<SQInteger>::max())),
        "streaming distance handles the exact budget and extreme signed ranges");
    ctx.threshold = threshold;
    const bool debug = v->_sharedstate->_debuginfo;
    sq_enabledebuginfo(v, SQTrue);
    CHECK(run(v, _SC(R"(
        function countdown(n, last=7) {
            while(n>0) {
                last=n
                --n
            }
            return last+n
        }
        if(countdown(9)!=1 || countdown(0)!=7) throw "decreasing counter"
    )")), "debug line records and a decreasing bound preserve the last copy");
    sq_enabledebuginfo(v, debug);
    SQJitObservation descending = {};
    CHECK(sqjit_observe_proto(proto(v, _SC("countdown")), descending) && descending.loop.successes > 0,
        "native entry executed a decreasing counter with debug line records");
    CHECK(run(v, _SC(R"(
        function score_values(data, count, factor=2) {
            local total=0
            for(local i=0; i<count; ++i) {
                local x=data[i]
                if(x<0) total-=x
                else total+=x*factor
            }
            return total
        }
        if(score_values([2,-3,4],3)!=15) throw "integer branches"
        if(score_values([2,-3,4.5],3)!=16.0) throw "replayed partial sum"
        local caught=false
        try { score_values([2,-3],3) } catch(e) { caught=true }
        if(!caught) throw "missing bounds error"
    )")), "late array guards preserve both mixed arithmetic and VM errors");
    auto *p = proto(v, _SC("score_values"));
    auto *loop = p && p->_jit ? &p->_jit->_first_loop : nullptr;
    const bool shape = loop && loop->has_succeeded && loop->code.Entry() && p->_stacksize >= 7 &&
        p->_instructions[loop->header].op == _OP_JCMP &&
        p->_instructions[loop->header]._arg0 == 2 && p->_instructions[loop->header]._arg2 == 5;
    CHECK(shape, "branching array reduction installed and executed the expected native loop");
    if(!shape) return;
    const auto entry = (SQJitNativeLoopFn)loop->code.Entry();
    for(int mode = 0; mode < 7; ++mode) {
        std::vector<SQObjectPtr> frame(p->_stacksize);
        frame[0] = v->_roottable;
        frame[1] = SQArray::Create(v->_sharedstate, 3);
        auto &values = _array(frame[1])->_values;
        values[0] = SQInteger(2); values[1] = SQInteger(-3); values[2] = SQInteger(4);
        frame[2] = SQInteger(3); frame[3] = SQInteger(2);
        frame[4] = SQInteger(7); frame[5] = SQInteger(0);
        if(mode == 1) frame[2] = SQInteger(0);
        if(mode == 2) values[2] = SQFloat(4.5);
        if(mode == 3) frame[2] = SQInteger(4);
        if(mode == 4) frame[5] = SQInteger(-1);
        if(mode == 5) frame[6] = v->_roottable;
        if(mode == 6) frame[3] = SQFloat(2.5);
        const auto before = frame;
        SQInteger next = loop->header;
        auto status = entry(frame.data(), &next, nullptr);
        if(mode == 0) {
            CHECK(status == SQ_JIT_NATIVE_RETURNED && next == loop->exit &&
                _integer(frame[4]) == 22 && _integer(frame[5]) == 3,
                "both branches contribute to the incoming sum before committing");
            continue;
        }
        CHECK(mode == 1 ? status == SQ_JIT_NATIVE_RETURNED && next == loop->exit :
            status == SQ_JIT_NATIVE_GUARD_FAILED && next == loop->header,
            "empty loop returns and failed guards resume the original comparison");
        for(size_t n = 0; n < frame.size(); ++n)
            CHECK(sq_type(frame[n]) == sq_type(before[n]) && frame[n]._unVal.raw == before[n]._unVal.raw,
                "empty loop and guard exits leave all input and temporary slots unchanged");
    }
}

static void check_arm_loop_entry(SQVM *v, int &rc)
{
    auto &ctx = sqjit_context(v->_sharedstate);
    const bool precise = ctx.precise_exits;
    ctx.precise_exits = true;
    CHECK(run(v, _SC(R"(
        function shift_counted(a, x, shift) {
            a[0]=a[0]+1
            return (~(x << shift) ^ 85) & 255
        }
        local a=[0]
        if(shift_counted(a,3,65)!=172 || a[0]!=1) throw "shift result"
        local caught=false
        try { shift_counted(a,3,1.5) } catch(e) { caught=true }
        if(!caught || a[0]!=2) throw "shift side exit replayed a store"
    )")), "a failing bitwise operation resumes after the committed array update");
    SQJitObservation precise_bits = {};
    CHECK(sqjit_observe_proto(proto(v, _SC("shift_counted")), precise_bits) &&
        precise_bits.frame.successes == 1 && precise_bits.frame.side_exits == 1,
        "both the native bitwise result and the exact error continuation executed");
    ctx.precise_exits = precise;
    // Default arguments keep these functions on the loop-entry path.
    CHECK(run(v, _SC(R"(
        function consume_until(a, start=0) {
            local i=start, sum=0
            while(a[i++] != 0) sum+=i
            return i*100+sum
        }
        if(consume_until([1,1,1,1,0,0])!=510) throw "double increment at entry"
        if(consume_until([0])!=100) throw "empty loop checked twice"
        class EntryLeft { x=1; function read(){ return this.x } }
        class EntryRight { y=2; function read(){ return this.y } }
        function read_four(a, sum=0) {
            for(local i=0; i<4; ++i) {
                local obj=a[i]
                sum+=obj.read()
            }
            return sum
        }
        local a=EntryLeft(), b=EntryRight()
        if(read_four([a,a,a,a])!=4) throw "monomorphic loop"
        if(read_four([a,b,a,b])!=6) throw "lost bound during replay"
    )")), "loop entry preserves executed condition effects and restores reused bounds");
    SQJitObservation loop = {};
    CHECK(sqjit_observe_proto(proto(v, _SC("consume_until")), loop) && loop.loop_compile_attempts > 0,
        "side-effecting condition reached loop compilation");
    CHECK(sqjit_observe_proto(proto(v, _SC("read_four")), loop) && loop.loop.successes > 0 &&
        loop.loop.guard_failures > 0, "native loop and polymorphic guard failure both executed");
}
#endif

#if SQJIT_HAS_X64_NATIVE
static void check_x64_predicates(SQVM *v, SQVM *interpreter, int &rc)
{
    const SQChar *cases = _SC(R"(
        function between(x, lo, hi) { return x >= lo && x <= hi }
        function outside(x, lo, hi) { return x < lo || x > hi }
        function negated(x) { return !(x + 0) }
        function first_truthy(a, b) { return (a + 0) || (b + 0) }
        function mixed_result(a, b) { return (a < 0) || (b + 0) }
        function remainder_if(x, divisor) { return (x + 0) && (20 % divisor) }
        function count_letters(n=0) {
            local count = 0
            for(local i=0; i<n; i++) {
                local c = i & 127
                if(!((c >= 65 && c <= 90) || (c >= 97 && c <= 122))) continue
                count++
            }
            return count
        }
        foreach(x in [0x8000000000000000, -1, 0, 1, 0x7fffffffffffffff]) {
            local a = between(x,-1,0), b = outside(x,-1,0)
            if(typeof a != "bool" || typeof b != "bool" || a != (x == -1 || x == 0) || a == b)
                throw "signed comparison or result tag"
            if(negated(x) != (x == 0) || typeof negated(x) != "bool") throw "logical negation"
            local first = first_truthy(x,17)
            if(typeof first != "integer" || first != (x == 0 ? 17 : x)) throw "short-circuit result"
        }
        if(remainder_if(0,0) != 0 || remainder_if(-1,6) != 2) throw "wrong AND edge"
        local caught = false
        try { remainder_if(1,0) } catch(e) { caught = true }
        if(!caught) throw "skipped modulo by zero"
        if(!between("m","a","z") || outside("m","a","z")) throw "type guard fallback"
        if(typeof mixed_result(-1, 7) != "bool" || mixed_result(0, 7) != 7)
            throw "short-circuit join lost its result type"
        if(count_letters(0) != 0 || count_letters(1024) != 416) throw "loop predicate"
    )");
    CHECK(run(interpreter, cases) && run(v, cases), "predicate results, types and exceptions match the VM");
    for(auto name : {_SC("between"), _SC("outside"), _SC("negated"), _SC("first_truthy"), _SC("remainder_if")}) {
        SQJitObservation obs = {};
        CHECK(sqjit_observe_proto(proto(v,name), obs) && obs.compilation.backend == SQ_JIT_BACKEND_X64 &&
            obs.direct.successes + obs.frame.successes > 0, "predicate ran through a native function entry");
    }
    SQJitObservation obs = {};
    CHECK(sqjit_observe_proto(proto(v, _SC("count_letters")), obs) && obs.loop.successes > 0,
        "nested predicates executed through the native loop entry");
}

static void check_x64_string_index(SQVM *v, SQVM *interpreter, int &rc)
{
    const SQChar *warm = _SC(R"(
        function byte_at(s, i) { return s[i] }
        function first_byte(s) { return s[0] }
        function last_byte(s) { return s[-1] }
        function field_byte(obj, i) { return obj.text[i] }
        function byte_sum(s, n=0) {
            local sum = 0
            for(local i=0; i<n; i++) sum += s[i & 3]
            return sum
        }
        local s = "\x80\x00\xff\x41", obj = {text = s}
        for(local i=0; i<12; i++) {
            if(byte_at(s, 0) != 128 || byte_at(s, 1) != 0 || byte_at(s, -2) != 255 ||
                byte_at(s, -4) != 128 || typeof byte_at(s, 3) != "integer") throw "indexed byte"
            if(first_byte(s) != 128 || last_byte(s) != 65 || field_byte(obj, 2) != 255)
                throw "constant index or field string"
        }
        if(byte_sum(s, 400) != 44800) throw "indexed byte loop"
    )");
    CHECK(run(interpreter, warm) && run(v, warm), "unsigned bytes, embedded NUL and negative string indices");
    for(auto name : {_SC("byte_at"), _SC("first_byte"), _SC("last_byte"), _SC("field_byte")}) {
        SQJitObservation obs = {};
        CHECK(sqjit_observe_proto(proto(v, name), obs) && obs.compilation.backend == SQ_JIT_BACKEND_X64 &&
            obs.direct.successes + obs.frame.successes > 0,
            "string indexing ran through the native function entry");
    }
    SQJitObservation loop = {};
    CHECK(sqjit_observe_proto(proto(v, _SC("byte_sum")), loop) && loop.loop.successes > 0,
        "string indexing ran through the native loop entry");
    const SQChar *edges = _SC(R"(
        function float_key(s) { return s[1.5] }
        function bool_key(s) { return s[true] }
        foreach(pair in [["",0], ["abc",3], ["abc",-4], ["x",0x8000000000000000],
                         ["x",0x7fffffffffffffff], [null,0]]) {
            local caught = false
            try { byte_at(pair[0],pair[1]) } catch(e) { caught = true }
            if(!caught) throw "missing string index error"
        }
        local caught = false
        try { bool_key("abc") } catch(e) { caught = true }
        if(!caught || float_key("abc") != 98 || byte_at([10,20],1) != 20 || byte_at("abc",1.5) != 98 ||
            field_byte({text=[31,42]},1) != 42) throw "indexed receiver or key fallback"
    )");
    CHECK(run(interpreter, edges) && run(v, edges), "string index guard exits preserve VM results and errors");
}

#endif

#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
static void check_short_counted_loops(SQVM *v, int &rc)
{
    auto &ctx = sqjit_context(v->_sharedstate);
    const SQInteger previous = ctx.threshold;
    ctx.threshold = 4;
    CHECK(run(v, _SC(R"(
        function counted(lo, hi=0) {
            local sum = 0
            for(; lo < hi; lo++) sum += lo & 1
            return sum
        }
        function changing_bound(n=0) {
            local sum = 0
            for(local i=0; i<n; i++) { n = 18; sum += i & 1 }
            return sum
        }
        for(local j=0; j<16; j++) {
            if(counted(-2, 2) != 2 || counted(7, 7) != 0) throw "short loop"
            if(changing_bound(0) != 0) throw "zero-trip loop"
        }
        if(changing_bound(2) != 9) throw "mutable bound"
    )")), "short calls and a body that changes its comparison bound");
    SQFunctionProto *p = proto(v, _SC("counted"));
    SQJitObservation before = {}, after = {};
    CHECK(p && p->_jit && !p->_jit->_short_counted_headers.empty() &&
        sqjit_observe_proto(p, before) && before.loop_compile_attempts == 0,
        "repeated short calls leave the counted loop eligible for later compilation");
    auto *changing = proto(v, _SC("changing_bound"));
    CHECK(changing && changing->_jit && changing->_jit->_short_counted_headers.empty(),
        "a changing bound never receives the unit-stride hint");
    CHECK(run(v, _SC("if(counted(-32,32) != 32) throw \"long loop\";")),
        "a later call can immediately enter the same loop with a longer range");
    CHECK(sqjit_observe_proto(p, after) && after.loop.successes > 0,
        "the long invocation actually executes native code");
    before = after;
    CHECK(run(v, _SC("if(counted(1,4) != 2) throw \"short after long\";")),
        "short calls still produce the right value after native installation");
    CHECK(sqjit_observe_proto(p, after) && after.loop.attempts == before.loop.attempts,
        "the short call avoids a native transition");
    ctx.threshold = 1;
    before = after;
    CHECK(run(v, _SC("if(counted(1,4) != 2) throw 1;")) && sqjit_observe_proto(p, after) &&
        after.loop.successes > before.loop.successes, "forced OSR overrides the cached short-loop hint");
    CHECK(!SQJitProto::ShortIntegerRange(SQObjectPtr(std::numeric_limits<SQInteger>::min()),
            SQObjectPtr(std::numeric_limits<SQInteger>::max())) &&
        !SQJitProto::ShortIntegerRange(SQObjectPtr(false), SQObjectPtr(SQInteger(3))),
        "wide signed distances and non-integers are never mistaken for a short range");
    ctx.threshold = previous;
}

static void check_independent_loops(int &rc)
{
    SQVM *v = sq_open(128), *interpreter = sq_open(128);
    if(!v || !interpreter) {
        CHECK(false, "open independent loop test VMs");
        if(v) sq_close(v);
        if(interpreter) sq_close(interpreter);
        return;
    }
    auto &ctx = sqjit_context(v->_sharedstate);
    ctx.enabled = true;
    ctx.threshold = 4;
    sqjit_observe_enable(v);
    sqjit_context(interpreter->_sharedstate).enabled = false;
    const SQChar *setup = _SC(R"(
        function independent_loops(seq, n, m=0) {
            local total = 0
            for(local i=0; i<n; i++) total += seq[0]
            for(local i=0; i<m; i++) total += i
            for(local i=0; i<m; i++) total += i & 1
            return total
        }
        for(local j=0; j<12; j++)
            if(independent_loops([2],2,2) != 6) throw "short disjoint loops"
    )");
    CHECK(run(interpreter, setup) && run(v, setup), "alternating short loops match the interpreter");
    auto *p = proto(v, _SC("independent_loops"));
    SQJitObservation obs = {};
    CHECK(p && sqjit_observe_proto(p, obs) && obs.loop_compile_attempts == 0,
        "each short header remains deferred after another header runs");
    const SQInteger tries = ctx.Diagnostics().total.loop_try_attempts;
    CHECK(run(v, _SC("independent_loops([2],2,2);")) &&
        ctx.Diagnostics().total.loop_try_attempts == tries,
        "alternating short headers bypass the loop dispatcher after warmup");
    const SQChar *warm = _SC("if(independent_loops([2],64,64) != 2176) throw \"long loops\";");
    CHECK(run(interpreter, warm) && run(v, warm), "three disjoint long loops match the interpreter");
    std::vector<SQJitLoopState *> entries;
    if(p && p->_jit) {
        for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
            auto *loop = p->_jit->FindLoop(ip);
            if(loop && loop->code.Entry() && loop->has_succeeded) entries.push_back(loop);
        }
    }
    CHECK(entries.size() == 3, "all three long loops install and execute native code");
    if(entries.size() == 3) {
        const void *mapping = entries[0]->code.Entry();
        auto *first = sqjit_diag_get_loop(p, entries[0]->header);
        auto *second = sqjit_diag_get_loop(p, entries[1]->header);
        auto *third = sqjit_diag_get_loop(p, entries[2]->header);
        const auto first_before = *first, second_before = *second, third_before = *third;
        const SQChar *miss = _SC(R"(
            class LoopProxy {
                calls = 0
                function _get(index) { calls++; return 3 }
            }
            local proxy = LoopProxy()
            if(independent_loops(proxy,64,64) != 2240 || proxy.calls != 64)
                throw "guard replayed an effect or used the wrong loop exit"
        )");
        CHECK(run(interpreter, miss) && run(v, miss), "late receiver miss publishes each getter exactly once");
        CHECK(first->exec_guard_failures > first_before.exec_guard_failures &&
            first->backoff_skips > first_before.backoff_skips && entries[0]->code.Entry() == mapping,
            "first loop retains its compiled mapping through guard backoff");
        CHECK(second->exec_successes > second_before.exec_successes &&
            third->exec_successes > third_before.exec_successes &&
            second->exec_guard_failures == second_before.exec_guard_failures &&
            third->exec_guard_failures == third_before.exec_guard_failures,
            "siblings enter their own mappings while the first header is backing off");

        ctx.collect_stats = false;
        auto *loop = entries[0];
        loop->guard_fail_count = 2;
        loop->backoff_delay = SQ_JIT_LOOP_GUARD_BACKOFF_INITIAL;
        loop->backoff_until = ctx.loop_tick + 1024;
        CHECK(run(v, warm) && loop->guard_fail_count == 2 && loop->backoff_until > ctx.loop_tick,
            "an unobserved native loop honors its backoff without charging a miss");
        ctx.loop_tick = loop->backoff_until;
        CHECK(run(v, warm) && loop->guard_fail_count <= 1 && loop->backoff_until == 0 &&
            loop->code.Entry() == mapping, "a successful warm loop retires its expired backoff");
        CHECK(run(v, warm) && loop->guard_fail_count == 0 && loop->backoff_delay == 0,
            "subsequent native success clears the remaining guard debt");
        ctx.collect_stats = true;
    }
    const SQChar *nested = _SC(R"(
        function nested_headers(n, m=0) {
            local sum = 0
            for(local i=0; i<n; i++) {
                for(local j=0; j<m; j++) sum += (i+j) & 3
            }
            if(n > 1) {
                for(local k=0; k<n; k++) sum += k & 1
                for(local k=0; k<n; k++) sum += k & 3
            }
            return sum
        }
        if(nested_headers(1,40) != 60) throw "inner loop"
    )");
    CHECK(run(interpreter, nested) && run(v, nested), "warm only the inner loop of the nested fixture");
    auto *nested_proto = proto(v, _SC("nested_headers"));
    SQJitLoopState *inner = nullptr;
    if(nested_proto && nested_proto->_jit) {
        for(SQInteger ip = 0; ip < nested_proto->_ninstructions; ++ip) {
            auto *loop = nested_proto->_jit->FindLoop(ip);
            if(loop && loop->has_succeeded) inner = loop;
        }
    }
    CHECK(inner, "inner header enters native code before outer header becomes hot");
    if(inner) {
        const SQInteger inner_ip = inner->header, inner_exit = inner->exit;
        const void *mapping = inner->code.Entry();
        const size_t siblings = nested_proto->_jit->_other_loops.size();
        const SQChar *outer_hot = _SC("if(nested_headers(64,40) != 3968) throw \"outer loop\";");
        CHECK(run(interpreter, outer_hot) && run(v, outer_hot), "compiled enclosing loop matches interpreter");
        bool enclosing = false;
        for(SQInteger ip = 0; ip < inner_ip; ++ip) {
            auto *outer = nested_proto->_jit->FindLoop(ip);
            if(outer && outer->exit >= inner_exit && outer->has_succeeded) enclosing = true;
        }
        auto *retained = nested_proto->_jit->FindLoop(inner_ip);
        CHECK(enclosing && retained == inner && retained->code.Entry() == mapping &&
            nested_proto->_jit->_other_loops.size() >= siblings + 2,
            "installing outer and previously unseen sibling entries preserves the active inner mapping");
    }
    sq_close(interpreter);
    sq_close(v);
}

#endif

#if SQJIT_HAS_X64_NATIVE
static void check_x64_local_increments(SQVM *v, SQVM *interpreter, int &rc)
{
    const SQChar *cases = _SC(R"(
        function int_steps(x) { local old=x++; local now=++x; return old+now+x }
        function float_steps(x) { local old=x--; local now=--x; return old+now+x }
        function prefix_one(x) { return ++x }
        function prefix_minus(x) { return --x }
        function literal_postfix(x) { local c=11; local old=c--; return x+old+c }
        function nonnumeric_step() { local flag=true; return ++flag }
        function nonnumeric_loop(n=0) {
            local sum=0
            for(local i=0;i<n;++i) { local flag=true; if(i==6) ++flag; sum+=i }
            return sum
        }
        function float_loop(x,n=0) {
            local sum=0.0
            for(local i=0;i<n;++i) { sum+=x++; sum+=++x }
            return sum
        }
        function int_loop(x,n=0) {
            local sum=0
            for(local i=n;i>0;--i) { sum+=x--; sum+=--x }
            return sum
        }
        function step_leaf(x) { local before=x++; return before+ ++x }
        function call_step(n=0) {
            local sum=0
            for(local i=0;i<n;++i) sum+=step_leaf(i)
            return sum
        }
        function float_leaf(x) { local old=x--; return old+ --x }
        function call_float_leaf(x,n=0) {
            local sum=0.0
            for(local i=0;i<n;i++) { sum+=float_leaf(x); ++x }
            return sum
        }
        function bump_values(row,values,n=0) {
            local sum=0
            for(local i=0;i<n;++i) {
                row[0]=row[0]+1
                local value=values[i&3]
                sum+=++value
            }
            return sum
        }
        for(local k=0;k<6;k++) {
            if(int_steps(10)!=34 || float_steps(3.5)!=6.5 ||
                literal_postfix(100)!=121 ||
                prefix_one(0x7fffffffffffffff)!=0x8000000000000000 ||
                prefix_minus(0x8000000000000000)!=0x7fffffffffffffff) throw "increment expression"
            if(int_loop(10,3)!=42 || float_loop(0.5,3)!=21.0 ||
                call_step(32)!=1056 || call_float_leaf(2.5,3)!=15.0) throw "increment loops"
            local row=[0]
            if(bump_values(row,[1,2,3,4],8)!=28 || row[0]!=8) throw "array increment"
            local caught=0
            try { nonnumeric_step() } catch(e) { ++caught }
            try { nonnumeric_loop(8) } catch(e) { ++caught }
            if(caught!=2 || nonnumeric_loop(5)!=10) throw "nonnumeric local increment"
        }
    )");
    CHECK(run(interpreter, cases) && run(v, cases), "prefix and postfix updates agree with the interpreter");
    for(const SQChar *name : {_SC("int_steps"), _SC("float_steps"), _SC("prefix_one"), _SC("prefix_minus"), _SC("literal_postfix")}) {
        SQJitObservation obs = {};
        CHECK(sqjit_observe_proto(proto(v, name), obs) && obs.frame.successes + obs.direct.successes > 0,
            "the integer and floating functions ran in native code");
    }
    for(const SQChar *name : {_SC("int_loop"), _SC("float_loop"), _SC("call_step"), _SC("call_float_leaf")}) {
        SQJitObservation obs = {};
        CHECK(sqjit_observe_proto(proto(v, name), obs) && obs.loop.successes > 0,
            "the update and leaf-calling loops ran at a native backedge");
    }
    auto *p = proto(v, _SC("bump_values"));
    SQJitObservation before = {}, after = {};
    CHECK(sqjit_observe_proto(p, before) && before.loop.successes > 0, "warm numeric writes reached native code");
    const SQChar *late = _SC(R"(
        class AddCounter {
            calls=0
            function _add(delta) { calls++; return 40+delta }
        }
        local c=AddCounter(), row=[0]
        if(bump_values(row,[1,2,3,c],8)!=100 || row[0]!=8 || c.calls!=2) throw "increment guard replay"
    )");
    CHECK(run(interpreter, late) && run(v, late) && sqjit_observe_proto(p, after) &&
        after.loop.guard_failures > before.loop.guard_failures, "late operand change replays each store and _add exactly once");

    SQJitExecutionScope execution(sqjit_context(v->_sharedstate), v);
    // The VM ignores INCL's first operand, including when it names a different live value.
    for(int ignored : {2, 255}) {
        SQObjectPtr owner(SQFunctionProto::Create(v->_sharedstate, 3, 0, 3, 0, 0, 0, 0, 0));
        SQFunctionProto *fn = _funcproto(owner);
        fn->_stacksize = 4;
        fn->_varparams = 0;
        const int delta = ignored == 2 ? -128 : 127;
        fn->_instructions[0] = SQInstruction(_OP_INCL, ignored, 1, 0, delta);
        fn->_instructions[1] = SQInstruction(_OP_ADD, 3, 1, 2);
        fn->_instructions[2] = SQInstruction(_OP_RETURN, 1, 3);
        SQObjectPtr frame[] = {v->_roottable, SQObjectPtr(SQInteger(200)), SQObjectPtr(SQInteger(900)), SQObjectPtr()};
        SQJitNative code;
        auto compiled = sqjit_backend_compile_proto(fn, frame, nullptr, &code);
        CHECK(compiled, compiled.reason ? compiled.reason : "compile prefix update with ignored arg0");
        if(!code._code) continue;
        SQObjectPtr out;
        auto entry = (SQJitNativeObjectFn)code._code.Entry();
        CHECK(entry(frame, &out, nullptr) == SQ_JIT_NATIVE_RETURNED && sq_type(out) == OT_INTEGER &&
            _integer(out) == 1100+delta, "signed byte increment updates only arg1");
    }
}

static void check_x64_compound_arrays(SQVM *v, SQVM *interpreter, int &rc)
{
    const SQChar *warm = _SC(R"(
        function compound(a,k,v) { return a[k]+=v }
        function nested_mul(rows,k,v) { local a=rows[0]; return a[k]*=v }
        function fill_many(a,n=0) { for(local i=0;i<n;++i) a[i]+=1 }
        function divide_cell(a,k,v) { return a[k]/=v }
        function updates(a,b,n=0) {
            local sum=0
            for(local i=0;i<n;++i) { sum+=(a[0]+=3); sum+=(b[i&3]-=2) }
            return sum
        }
        for(local k=0;k<6;k++) {
            local a=[0x7fffffffffffffff]
            if(compound(a,0,1)!=0x8000000000000000 || a[0]!=0x8000000000000000) throw "add wrap"
            a[0]=0x4000000000000001
            if(nested_mul([a],0,4)!=4 || a[0]!=4) throw "mul wrap"
            a=[1]; local b=[20,21,22,23]
            if(updates(a,b,8)!=264 || a[0]!=25 || b[3]!=19) throw "distinct arrays"
            fill_many(array(8,0),8)
            if(divide_cell([21],0,3)!=7) throw "divide fallback"
        }
    )");
    CHECK(run(interpreter, warm) && run(v, warm), "compound expressions preserve their result, contents and wrapping");
    for(const SQChar *name : {_SC("compound"), _SC("nested_mul")}) {
        SQJitObservation obs = {};
        CHECK(sqjit_observe_proto(proto(v, name), obs) && obs.direct.successes + obs.frame.successes > 0,
            "compound stores ran natively through stack and nested array receivers");
    }
    SQJitObservation before = {}, after = {};
    auto *updates = proto(v, _SC("updates"));
    CHECK(sqjit_observe_proto(updates, before) && before.loop.successes > 0, "warm compound loop entered native code");
    const SQChar *late = _SC(R"(
        local same=[0,0,0,0]
        updates(same,same,8)
        if(same[0]!=20 || same[1]!=-4 || same[2]!=-4 || same[3]!=-4) throw "alias"
        local a=[1], b=[20,21,22], caught=false
        try { updates(a,b,7) } catch(e) { caught=true }
        if(!caught || a[0]!=13 || b[0]!=18 || b[1]!=19 || b[2]!=20) throw "late bounds"
        class Counter {
            reads=0; writes=0; cell=7
            function _get(idx) { ++reads; return cell }
            function _set(idx,v) { ++writes; cell=v }
        }
        local proxy=Counter()
        if(compound(proxy,0,3)!=10 || proxy.reads!=1 || proxy.writes!=1 || proxy.cell!=10) throw "callbacks"
        local floats=[1.25]
        if(compound(floats,0,2)!=3.25 || floats[0]!=3.25) throw "float fallback"
    )");
    CHECK(run(interpreter, late) && run(v, late) && sqjit_observe_proto(updates, after) &&
        after.loop.guard_failures > before.loop.guard_failures, "compound guards preserve aliases, exceptions and callback counts");

    auto *fill = proto(v, _SC("fill_many"));
    CHECK(sqjit_observe_proto(fill, before) && before.loop.successes > 0, "distinct compound writes enter native code");
    const SQChar *exhaust = _SC(R"(
        local cells=array(65540,0)
        fill_many(cells,cells.len())
        foreach(value in cells) if(value!=1) throw "lost or duplicated compound write"
    )");
    CHECK(run(interpreter, exhaust) && run(v, exhaust) && sqjit_observe_proto(fill, after) &&
        after.loop.guard_failures > before.loop.guard_failures, "journal exhaustion restores all writes before replay");

    // A result can reuse any input slot. The right operand, index and array
    // identity must all be consumed before publishing the computed number.
    SQJitExecutionScope execution(sqjit_context(v->_sharedstate), v);
    for(int dest : {1, 2, 3}) {
        SQObjectPtr owner(SQFunctionProto::Create(v->_sharedstate, 2, 0, 4, 0, 0, 0, 0, 0));
        SQFunctionProto *fn = _funcproto(owner);
        fn->_stacksize = 4;
        fn->_varparams = 0;
        fn->_instructions[0] = SQInstruction(_OP_COMPARITH, dest, (1<<16)|3, 2, '+');
        fn->_instructions[1] = SQInstruction(_OP_RETURN, 1, dest);
        SQObjectPtr a(SQArray::Create(v->_sharedstate, 1));
        _array(a)->_values[0] = SQInteger(19);
        SQObjectPtr frame[] = {v->_roottable, a, SQObjectPtr(SQInteger(0)), SQObjectPtr(SQInteger(23))};
        SQJitNative code;
        auto compiled = sqjit_backend_compile_proto(fn, frame, nullptr, &code);
        CHECK(compiled, "compile each compound result alias");
        if(!compiled) continue;
        SQObjectPtr out;
        auto entry = (SQJitNativeObjectFn)code._code.Entry();
        CHECK(entry(frame, &out, nullptr) == SQ_JIT_NATIVE_RETURNED && sq_type(out) == OT_INTEGER &&
            _integer(out) == 42 && _integer(_array(a)->_values[0]) == 42, "compound result can alias receiver, key or RHS");
    }
}

static void check_x64_indexed_reads(SQVM *v, SQVM *interpreter, int &rc)
{
    const SQChar *setup = _SC(R"(
        function gather(src, dst, counts, n=0) {
            local total=0
            for(local i=0;i<n;++i) {
                dst[i&3]=i
                counts[1]+=1
                total+=src[i&31]+src[0]+src[7]+src[8]+src[31]
            }
            return total
        }
        function float_reads(a,k) { return a[0]+a[7]+a[8]+a[k] }
        function store_float(src,dst,n=0) {
            local sum=0
            for(local i=0;i<n;++i) { dst[0]=1.5; sum+=src[0] }
            return sum
        }
        function retarget(src,dst,n=0) {
            local sum=0
            for(local i=0;i<n;++i) {
                local target=(i&1) ? src : dst
                target[0]=i
                sum+=src[0]
            }
            return sum
        }
        function extreme_index(a,n=0) {
            local s=0
            for(local i=0;i<n;++i) {
                if(i==6) s+=a[0x7fffffffffffffff]
                else s+=a[8]
            }
            return s
        }
        for(local k=0;k<6;++k) {
            local a=array(32,0), b=array(4,0), c=[0,0]
            for(local i=0;i<32;++i) a[i]=i
            if(gather(a,b,c,32)!=1968 || b[3]!=31 || c[1]!=32) throw "integer reads"
            a[0]=5
            if(gather(a,b,c,1)!=56) throw "stale entry values"
            if(float_reads(array(10,1.25),9)!=5.0 || extreme_index(a,5)!=40) throw "float or large index"
            if(store_float(array(40,3),[0],8)!=24 || retarget([20],[0],8)!=45) throw "mutable receivers"
        }
    )");
    CHECK(run(interpreter, setup) && run(v, setup), "constant and dynamic array reads match the interpreter");
    auto *p = proto(v, _SC("gather"));
    SQJitObservation warm = {}, changed = {}, floating = {};
    CHECK(sqjit_observe_proto(p, warm) && warm.loop.successes > 0, "the gather loop ran in native code");
    CHECK(sqjit_observe_proto(proto(v, _SC("float_reads")), floating) &&
        floating.frame.successes + floating.direct.successes > 0, "floating array reads ran in native code");
    const SQChar *aliases = _SC(R"(
        local a=array(32,10), counts=[0,0]
        if(gather(a,a,counts,4)!=126 || counts[1]!=4 || a[3]!=3) throw "receiver aliases SET"
        a=array(32,10)
        if(gather(a,array(4,0),a,4)!=202 || a[1]!=14) throw "receiver aliases COMPARITH"
        local f=array(40,3)
        if(store_float(f,f,8)!=12.0 || typeof f[0]!="float") throw "aliased element changes type"
        class ShrinkingWriter {
            src=null; writes=0
            constructor(a) { src=a }
            function _set(k,v) { ++writes; src[k]=v; if(writes==3) src.resize(0) }
        }
        f=array(40,3)
        local proxy=ShrinkingWriter(f), caught=false
        try { store_float(f,proxy,5) } catch(e) { caught=true }
        if(!caught || proxy.writes!=3 || f.len()!=0) throw "setter resized source"
    )");
    CHECK(run(interpreter, aliases) && run(v, aliases) && sqjit_observe_proto(p, changed) &&
        changed.loop.guard_failures > warm.loop.guard_failures, "aliased array identities leave the specialized loop");
    const SQChar *bounds = _SC(R"(
        local a=array(32,1), b=array(4,0), c=[0,0], caught=0
        local short=array(8,1)
        try { gather(short,b,c,2) } catch(e) { ++caught }
        if(caught!=1 || c[1]!=1) throw "short array replay"
        try { extreme_index(a,7) } catch(e) { ++caught }
        try { float_reads(array(10,0.5),-1) } catch(e) { ++caught }
        a[31]=0.25
        if(gather(a,b,c,2)!=8.5 || c[1]!=3 || caught!=3) throw "mixed tags and extreme indices"
    )");
    CHECK(run(interpreter, bounds) && run(v, bounds), "length, element-tag and unsigned bounds guards preserve VM results");
}

static void check_x64_array_sweep(SQVM *v, SQVM *interpreter, int &rc)
{
    const SQChar *warmup = _SC(R"(
        function sweep_rows(x, y, n, fail_at=0) {
            local sum = 0
            for(local i=0; i<n; i++) {
                local k=64+(i&7)
                x[k]=x[k]+1
                y[k]=y[k]+1
                if(i==fail_at) sum+=x[fail_at+8]
            }
            return sum
        }
        local a=array(73,10), b=array(73,20)
        if(sweep_rows(a,b,80,64)!=10 || a[64]!=20 || b[71]!=30) throw "wrong native sweep"
    )");
    CHECK(run(interpreter, warmup) && run(v, warmup), "warm a native sweep over two arrays");
    auto *p = proto(v, _SC("sweep_rows"));
    SQJitObservation warm = {}, after = {};
    CHECK(sqjit_observe_proto(p, warm) && warm.loop.successes > 0, "the write loop actually ran natively");
    const SQChar *late = _SC(R"(
        local row=array(72,0), caught=false
        try { sweep_rows(row,row,80,64) } catch(e) { caught=true }
        if(!caught) throw "expected a late bounds error"
        for(local k=64;k<72;++k) if(row[k]!=(k==64 ? 18 : 16)) throw "replayed or lost an aliased store"
    )");
    CHECK(run(interpreter, late) && run(v, late) && sqjit_observe_proto(p, after) &&
        after.loop.guard_failures > warm.loop.guard_failures,
        "a guard on the 65th iteration restores repeated writes before the interpreter raises the exception");
}

static void check_x64_array_swap(SQVM *v, SQVM *interpreter, int &rc)
{
    const SQChar *setup = _SC(R"(
        function rotate_buffers(a,b,n=0) {
            local sum = 0
            for(local i=0; i<n; i++) {
                a[0] = a[0] + 1
                local tmp = a
                a = b
                b = tmp
                sum += a[1]
            }
            return [a,b,sum]
        }
        foreach(n in [0,1,2,3]) {
            local x = [10,2], y = [20,3,99]
            local r = rotate_buffers(x,y,n)
            if(r[0] != ((n&1) ? y : x) || r[1] != ((n&1) ? x : y) ||
                r[2] != [0,3,5,8][n] || x[0] != 10+(n+1)/2 || y[0] != 20+n/2)
                throw "incorrect buffer identity or contents at loop exit"
        }
    )");
    CHECK(run(interpreter, setup) && run(v, setup), "zero, odd and even rotations match the interpreter");
    auto *p = proto(v, _SC("rotate_buffers"));
    SQJitObservation warm = {}, after = {};
    CHECK(sqjit_observe_proto(p, warm) && warm.loop.successes > 0,
        "the script rotates arrays through a native loop");
    const SQChar *edges = _SC(R"(
        local x=[10,2], y=[20,3.5]
        local r=rotate_buffers(x,y,2)
        if(r[0]!=x || r[1]!=y || r[2]!=5.5 || x[0]!=11 || y[0]!=21)
            throw "replaying a late element guard duplicated a heap write"
        local same=[10,4]
        r=rotate_buffers(same,same,3)
        if(r[0]!=same || r[1]!=same || same[0]!=13 || r[2]!=12) throw "aliased buffers"
        class BufferProxy {
            writes = 0
            function _get(k) { return k == 0 ? 10 : 4 }
            function _set(k,v) { if(k != 0 || v != 11) throw "wrong store"; writes++ }
        }
        local proxy=BufferProxy()
        r=rotate_buffers(proxy,y,1)
        if(r[1]!=proxy || r[2]!=3.5 || proxy.writes!=1) throw "receiver guard replayed a callback"
        function conditional_copy(a,b,saved,n=0) {
            local sum=0
            for(local i=0; i<n; i++) {
                if(i & 1) saved=a
                a=b
                b=saved
                sum+=a[0]
            }
            return [a,b,sum]
        }
        local third=[7], second=[20]
        r=conditional_copy([10],second,third,3)
        if(r[0]!=second || r[1]!=second || r[2]!=47) throw "branch into a partial swap"
        function exposed_buffer(a,b,n=0) {
            local holder=[null]
            for(local i=0; i<n; i++) {
                holder[0]=a
                local tmp=a
                a=b
                b=tmp
            }
            return [a,b,holder[0]]
        }
        r=exposed_buffer(x,y,3)
        if(r[0]!=y || r[1]!=x || r[2]!=x) throw "a buffer escapes through a store"
        local short=[7]
        local caught=false
        try { rotate_buffers(x,short,3) } catch(e) { caught=true }
        if(!caught || x[0]!=12 || short[0]!=7) throw "late bounds error"
    )");
    CHECK(run(interpreter, edges) && run(v, edges) && sqjit_observe_proto(p, after) &&
        after.loop.guard_failures > warm.loop.guard_failures,
        "element and bounds guards replay once and preserve aliases and exceptions");

    // No heap store in this fixture. A swap alone needs a journal, including
    // when the first or second pair of moves is encoded as one DMOVE.
    SQJitExecutionScope execution(sqjit_context(v->_sharedstate), v);
    for(int packing = 0; packing < 3; ++packing) {
        std::vector<SQInstruction> ops = {SQInstruction(_OP_JCMP, 3, 0, 4, CMP_L)};
        if(packing == 1) ops.emplace_back(_OP_DMOVE, 5, 1, 1, 2);
        else {
            ops.emplace_back(_OP_MOVE, 5, 1);
            if(packing == 2) ops.emplace_back(_OP_DMOVE, 1, 2, 2, 5);
            else ops.emplace_back(_OP_MOVE, 1, 2);
        }
        if(packing != 2) ops.emplace_back(_OP_MOVE, 2, 5);
        ops.emplace_back(_OP_LOADINT, 6, 0);
        ops.emplace_back(_OP_GET, 7, 1, 6);
        ops.emplace_back(_OP_PINCL, 7, 4, 0, 1);
        ops.emplace_back(_OP_JMP, 0, -(SQInteger)ops.size()-1);
        const SQInteger exit = (SQInteger)ops.size();
        ops.front()._arg1 = (SQInt32)exit - 1;
        ops.emplace_back(_OP_RETURN, 1, 1);
        SQObjectPtr owner(SQFunctionProto::Create(v->_sharedstate, ops.size(), 0, 8, 0, 0, 0, 0, 0));
        SQFunctionProto *proto = _funcproto(owner);
        proto->_stacksize = 8;
        std::copy(ops.begin(), ops.end(), proto->_instructions);
        SQObjectPtr a(SQArray::Create(v->_sharedstate, 1)), b(SQArray::Create(v->_sharedstate, 1));
        _array(a)->_values[0] = SQInteger(11);
        _array(b)->_values[0] = SQInteger(22);
        SQObjectPtr slots[] = {v->_roottable, a, b, SQObjectPtr(SQInteger(1)), SQObjectPtr(SQInteger(0)),
            SQObjectPtr(), SQObjectPtr(SQInteger(0)), SQObjectPtr(SQInteger(0))};
        SQJitProto jit;
        auto result = sqjit_backend_compile_loop(proto, slots, nullptr, 0, 0, exit-1, exit, &jit);
        CHECK(result.compiled, "contiguous VM assignments compile in all three encodings");
        if(!result) continue;
        auto entry = (SQJitNativeLoopFn)jit._first_loop.code.Entry();
        SQInteger next = -1;
        _array(b)->_values[0] = SQFloat(2.5);
        CHECK(entry(slots, &next, nullptr) == SQ_JIT_NATIVE_GUARD_FAILED && _array(slots[1]) == _array(a) &&
            _array(slots[2]) == _array(b) && sq_type(slots[5]) == OT_NULL && _integer(slots[4]) == 0,
            "guard after one swap restores both original owners, the temporary and the counter");
        _array(b)->_values[0] = SQInteger(22);
        int releases = 0;
        auto *counter = static_cast<int **>(sq_newuserdata(v, sizeof(int *)));
        *counter = &releases;
        sq_setreleasehook(v, -1, [](SQUserPointer value, SQInteger) -> SQInteger {
            ++**static_cast<int **>(value);
            return 0;
        });
        HSQOBJECT original;
        sq_getstackobj(v, -1, &original);
        slots[5] = original;
        sq_pop(v, 1);
        CHECK(entry(slots, &next, nullptr) == SQ_JIT_NATIVE_GUARD_FAILED &&
            sq_type(slots[5]) == OT_USERDATA && releases == 0,
            "entry refusal preserves the sole owner of a scratch value with a release hook");
        slots[5].Null();
        CHECK(releases == 1, "the scratch owner's release hook runs exactly at its explicit drop");
        slots[5] = a;
        CHECK(entry(slots, &next, nullptr) == SQ_JIT_NATIVE_RETURNED && next == exit &&
            _array(slots[1]) == _array(b) && _array(slots[2]) == _array(a) && _array(slots[5]) == _array(a),
            "successful native exit publishes both roots and the actual temporary");
    }
}

static void check_x64_loop_entry(SQVM *v, int &rc)
{
    SQObjectPtr owner(SQFunctionProto::Create(v->_sharedstate, 7, 0, 0, 0, 0, 0, 0, 0));
    SQFunctionProto *p = _funcproto(owner);
    p->_stacksize = 4;
    p->_instructions[0] = SQInstruction(_OP_LOADBOOL, 1, 1);
    p->_instructions[1] = SQInstruction(_OP_LOADBOOL, 1, 0);
    p->_instructions[2] = SQInstruction(_OP_JZ, 1, 3);
    p->_instructions[3] = SQInstruction(_OP_PINCL, 2, 2, 0, 1);
    p->_instructions[4] = SQInstruction(_OP_ADD, 3, 2, 3);
    p->_instructions[5] = SQInstruction(_OP_JMP, 0, -5);
    p->_instructions[6] = SQInstruction(_OP_RETURN, 1, 2);
    SQJitExecutionScope execution(sqjit_context(v->_sharedstate), v);
    SQObjectPtr slots[] = {v->_roottable, SQObjectPtr(false), SQObjectPtr((SQInteger)0), SQObjectPtr((SQInteger)7)};
    SQJitProto straight;
    auto result = sqjit_backend_compile_loop(p, slots, nullptr, 1, 2, 5, 6, &straight);
    CHECK(result.compiled, "x64 accepts a scalar literal on the only path to the branch");
    if(result) {
        SQInteger next = -1;
        auto entry = (SQJitNativeLoopFn)straight._first_loop.code.Entry();
        CHECK(entry(slots, &next, nullptr) == SQ_JIT_NATIVE_RETURNED && next == 6 && _integer(slots[2]) == 0,
            "literal-prefixed scalar loop takes its zero-trip exit");
    }

    // An incoming jump can reach the same branch with a different condition.
    p->_instructions[0] = SQInstruction(_OP_JMP, 0, 1);
    p->_instructions[3] = SQInstruction(_OP_INCL, 2, 2, 0, 1);
    slots[1] = true;
    SQJitProto joined;
    result = sqjit_backend_compile_loop(p, slots, nullptr, 1, 2, 5, 6, &joined);
    CHECK(result.compiled && result.backend == SQ_JIT_BACKEND_X64, "install the two-entry native loop");
    if(result) {
        SQInteger next = -1;
        auto entry = (SQJitNativeLoopFn)joined._first_loop.code.Entry();
        CHECK(entry(slots, &next, nullptr) == SQ_JIT_NATIVE_RETURNED && next == 6 &&
            _integer(slots[2]) == 1 && _integer(slots[3]) == 8 && !_integer(slots[1]),
            "VM branch runs the body once and native backedge reloads the false predicate");
        CHECK(entry(slots, &next, nullptr) == SQ_JIT_NATIVE_RETURNED && next == 6 && _integer(slots[2]) == 1,
            "same artifact skips the body when the VM condition is already false");

        slots[1] = true;
        slots[3] = SQString::Create(v->_sharedstate, _SC("slow"));
        CHECK(entry(slots, &next, nullptr) == SQ_JIT_NATIVE_SIDE_EXIT && next == 4 &&
            _integer(slots[2]) == 2 && sq_type(slots[3]) == OT_STRING,
            "guard resumes at addition after committing the preceding increment exactly once");
    }

    for(auto invalid : {SQInstruction(_OP_PINCL, 0xff, 2, 0, 1),
            SQInstruction(_OP_JCMP, 1, 2, 1, 255), SQInstruction(_OP_LOAD, 1, 0)}) {
        p->_instructions[3] = invalid;
        SQJitProto rejected;
        result = sqjit_backend_compile_loop(p, slots, nullptr, 1, 2, 5, 6, &rejected);
        CHECK(!result && result.ip == 3 && result.category == SQ_JIT_REJECT_INVALID_BYTECODE &&
            !rejected._first_loop.code, "baseline rejects an invalid operand before installing code");
    }
}

static void check_x64_baseline_arithmetic(SQVM *v, int &rc)
{
    // VM entry bypasses the false predicate. The backedge executes it once.
    const SQInstruction ops[] = {
        {_OP_JMP, 0, 1}, {_OP_LOADBOOL, 1, 0}, {_OP_JZ, 1, 10},
        {_OP_LOAD, 2, 0}, {_OP_MOVE, 3, 2}, {_OP_MUL, 3, 4, 3},
        {_OP_SUB, 3, 4, 3}, {_OP_DIV, 3, 5, 3}, {_OP_MOD, 3, 4, 3},
        {_OP_NE, 6, 4, 3}, {_OP_SET, 0xff, 7, 8, 3}, {_OP_GET, 9, 7, 8},
        {_OP_JMP, 0, -12}, {_OP_RETURN, 1, 9}
    };
    const SQInteger length = sizeof(ops) / sizeof(ops[0]);
    SQObjectPtr owner(SQFunctionProto::Create(v->_sharedstate, length, 1, 0, 0, 0, 0, 0, 0));
    auto *p = _funcproto(owner);
    p->_stacksize = 10;
    std::copy(ops, ops + length, p->_instructions);
    p->_literals[0] = SQInteger(7);
    SQObjectPtr slots[10];
    slots[1] = true;
    slots[4] = SQInteger(5);
    slots[5] = SQInteger(4);
    slots[7] = SQArray::Create(v->_sharedstate, 1);
    slots[8] = SQInteger(0);
    SQJitExecutionScope execution(sqjit_context(v->_sharedstate), v);
    SQJitProto jit;
    auto compiled = sqjit_backend_compile_loop(p, slots, nullptr, 1, 2, 12, 13, &jit);
    CHECK(compiled, "install native arithmetic and array loop");
    if(!compiled) return;
    auto entry = (SQJitNativeLoopFn)jit._first_loop.code.Entry();
    SQInteger next = -1;
    CHECK(entry(slots, &next, nullptr) == SQ_JIT_NATIVE_RETURNED && next == 13 &&
        sq_type(slots[9]) == OT_INTEGER && _integer(slots[9]) == 2 && _integer(slots[6]),
        "integer arithmetic, member readback and backedge match the VM");
    slots[1] = true;
    slots[5] = SQFloat(4);
    CHECK(entry(slots, &next, nullptr) == SQ_JIT_NATIVE_RETURNED && next == 13 &&
        sq_type(slots[9]) == OT_FLOAT && _float(slots[9]) == SQFloat(2.5),
        "the same native entry accepts mixed numeric operands");
    slots[1] = true;
    slots[5] = SQInteger(0);
    CHECK(entry(slots, &next, nullptr) == SQ_JIT_NATIVE_SIDE_EXIT && next == 7 &&
        _integer(slots[3]) == 30, "zero divisor resumes at DIV after preceding arithmetic");
    slots[5] = SQInteger(4);
    slots[8] = SQInteger(1);
    CHECK(entry(slots, &next, nullptr) == SQ_JIT_NATIVE_SIDE_EXIT && next == 10 &&
        _float(_array(slots[7])->_values[0]) == SQFloat(2.5),
        "out-of-range store resumes without modifying the array");
}

static void check_x64_loop_transfers(SQVM *v, int &rc)
{
    CHECK(run(v, _SC(
        "function baseline_getter(n=0) { local reads=0, bodies=0; "
        "local proxy={}.setdelegate({_get=function(k) { reads++; return bodies<n; }}); "
        "while(proxy.more) bodies++; return [reads,bodies]; } "
        "foreach(n in [0,1,16,31]) { local r=baseline_getter(n); "
        "if(r[0]!=n+1 || r[1]!=n) throw \"getter replay\"; }"
    )), "side exits evaluate a delegated getter exactly once per condition");
    SQJitObservation getter = {};
    CHECK(sqjit_observe_proto(proto(v, _SC("baseline_getter")), getter) && getter.loop.side_exits > 0,
        "delegated getter actually resumes the VM from native loop code");

    // A call loop must graduate from the checked iteration once its leaf is hot.
    auto &ctx = sqjit_context(v->_sharedstate);
    const SQInteger previous = ctx.threshold;
    ctx.threshold = 16;
    CHECK(run(v, _SC(
        "function baseline_step(acc,i) { return (acc*33+i+97)%1000003; } "
        "function baseline_calls(n=0) { local acc=7; "
        "for(local i=0;i<n;i++) acc=baseline_step(acc,i); return acc; } "
        "if(baseline_calls(4096)!=973181) throw \"scalar handoff\";"
    )), "loop with a cold scalar callee computes the interpreter checksum");
    ctx.threshold = previous;
    SQJitObservation calls = {};
    CHECK(sqjit_observe_proto(proto(v, _SC("baseline_calls")), calls) && calls.loop.successes > 0 &&
        calls.loop.attempts < 1024, "hot scalar loop completes without a native re-entry per iteration");

    CHECK(run(v, _SC("function baseline_read(a,n=0) { local sum=0; "
        "for(local i=0;i<n;i++) sum+=a[0]; return sum; }")), "define scalar array loop");
    SQObjectPtr read, array(SQArray::Create(v->_sharedstate, 1));
    _array(array)->_values[0] = SQInteger(5);
    if(!_table(v->_roottable)->Get(SQObjectPtr(SQString::Create(v->_sharedstate, _SC("baseline_read"))), read)) {
        CHECK(false, "look up scalar array loop");
        return;
    }
    auto read_loop = [&]() {
        SQInteger top = sq_gettop(v), value = -1;
        sq_pushobject(v, read);
        sq_pushroottable(v);
        sq_pushobject(v, array);
        sq_pushinteger(v, 64);
        CHECK(SQ_SUCCEEDED(sq_call(v, 3, SQTrue, SQTrue)) &&
            SQ_SUCCEEDED(sq_getinteger(v, -1, &value)) && value == 320, "sum from scalar array loop");
        sq_settop(v, top);
    };
    // Let the interpreter warm the loop before installing the first mapping.
    ctx.threshold = 16;
    v->temp_reg.Null();
    read_loop();
    ctx.threshold = previous;
    auto *p = _closure(read)->_function;
    SQJitObservation before = {}, after = {};
    CHECK(sqjit_observe_proto(p, before) && before.loop.successes > 0, "warm the scalar array loop");
    v->temp_reg = v->_roottable;
    read_loop();
    CHECK(sqjit_observe_proto(p, after) && after.loop.guard_failures > before.loop.guard_failures &&
        after.loop.successes > before.loop.successes && p->_jit && !p->_jit->_first_loop.code.checked_slots,
        "a transient getter temporary clears in the VM without compiling a second loop");
}

static void check_x64_long_branches(SQVM *v, int &rc)
{
    const SQInteger additions = 192;
    const SQInteger backedge = 3 + additions;
    const SQInteger exit = backedge + 1;
    SQObjectPtr owner(SQFunctionProto::Create(v->_sharedstate, exit + 1, 0, 0, 0, 0, 0, 0, 0));
    auto *p = _funcproto(owner);
    p->_stacksize = 4;
    p->_instructions[0] = SQInstruction(_OP_JMP, 0, 1);
    p->_instructions[1] = SQInstruction(_OP_LOADBOOL, 1, 0);
    p->_instructions[2] = SQInstruction(_OP_JZ, 1, exit - 3);
    for(SQInteger ip = 3; ip < backedge; ++ip)
        p->_instructions[ip] = SQInstruction(_OP_ADD, 2, 3, 2);
    p->_instructions[backedge] = SQInstruction(_OP_JMP, 0, -backedge);
    p->_instructions[exit] = SQInstruction(_OP_RETURN, 1, 2);

    SQObjectPtr slots[] = {v->_roottable, SQObjectPtr(true), SQObjectPtr(SQInteger(0)), SQObjectPtr(SQInteger(3))};
    SQJitExecutionScope execution(sqjit_context(v->_sharedstate), v);
    SQJitProto jit;
    auto compiled = sqjit_backend_compile_loop(p, slots, nullptr, 1, 2, backedge, exit, &jit);
    CHECK(compiled, "install a loop with branches spanning the original code buffer");
    if(!compiled) return;
    SQInteger next = -1;
    auto entry = (SQJitNativeLoopFn)jit._first_loop.code.Entry();
    CHECK(entry(slots, &next, nullptr) == SQ_JIT_NATIVE_RETURNED && next == exit &&
        _integer(slots[2]) == additions * 3 && !_integer(slots[1]),
        "forward exit and backedge survive code buffer growth");
}
#endif

#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
static void check_handwritten_dispatch(int &rc)
{
    SQVM *v = sq_open(64);
    CHECK(v, "open dispatch VM");
    if(!v) return;
    auto &ctx = sqjit_context(v->_sharedstate);
    ctx.enabled = true;
    ctx.collect_stats = false;
    ctx.threshold = 1000;
    CHECK(run(v, _SC(R"SQ(
        function identity(n) { if(n < 0) return -n; return n }
        function lower(a,b) { if(a < b) return a; return b }
        function upper(a,b) { if(a > b) return a; return b }
        function bounded(x,a,b) { if(x < a) return a; if(x > b) return b; return x }
        function inclusive(x,a,b) { if(x <= a) return a; if(x > b) return b; return x }
    )SQ")), "define dispatch helpers");
    // Keep these sites below the whole-function threshold.
    CHECK(run(v, _SC(R"SQ(
        function lookup(t) { return t.value }
        function invoke(t) { local r=t.read(); return r }
        local t={value=3, read=function(){return this.value}}
        for(local i=0; i<4; ++i) {
            t.value=i
            if(lookup(t)!=i || invoke(t)!=i) throw "stale value"
        }
        for(local i=0; i<100; ++i) t[i] <- i
        if(lookup(t)!=3 || invoke(t)!=3) throw "rehash"
        delete t.value
        t.setdelegate({value=17})
        if(lookup(t)!=17 || invoke(t)!=17) throw "delegate"
        t.value <- 41
        t.read = function(){return this.value+1}
        if(lookup(t)!=41 || invoke(t)!=42) throw "replacement"
        local other={value=19}
        if(lookup(other)!=19) throw "receiver"
        local obj={id=9}
        other.value=obj.weakref()
        if(lookup(other)!=obj || lookup(other).id!=9) throw "weak"
        local caught=false
        try { lookup({other=1}) } catch(e) { caught=true }
        if(!caught) throw "missing field"
    )SQ")), "checked lookup follows live keys, methods and delegates");
    auto *lookup = proto(v, _SC("lookup"));
    bool trained = false;
    if(ctx.dispatch && lookup) {
        for(SQInteger ip=0; ip<lookup->_ninstructions; ++ip) {
            const auto *ins = lookup->_instructions + ip;
            if(ins->op == _OP_GETK && ctx.dispatch->Hint(ins+1)) trained = true;
        }
    }
    CHECK(trained, "interpreted table access trains a JIT slot hint");
    sq_pushroottable(v);
    sq_pushstring(v, _SC("numbers"), -1);
    sq_getdefaultdelegate(v, OT_INTEGER);
    CHECK(SQ_SUCCEEDED(sq_newslot(v, -3, SQFalse)), "expose live numeric delegate");
    sq_pop(v, 1);
    CHECK(run(v, _SC(R"SQ(
        function convert(n) { local r=n.tofloat(); return r }
        local original=numbers.tofloat
        if(convert(4)!=4.0 || typeof convert(3)!="float" || convert(-0.25)!=-0.25) throw 1
        numbers.tofloat=function(){return 18}
        if(convert(2)!=18) throw 2
        numbers.tofloat=original
        if(convert(2)!=2.0 || convert("1.5")!=1.5) throw 3
        local caught=false
        try { convert("bad") } catch(e) { caught=true }
        if(!caught) throw 4
    )SQ")), "numeric call checks the current target and preserves string conversions");
    // Reject the whole function independently of its loop. With stats off,
    // changing the callback must still reopen the rejected header.
    ctx.threshold = 16;
    CHECK(run(v, _SC(R"SQ(
        function trapped(i) { try { return i } catch(e) { return 0 } }
        function reduce(fn,n) {
            local sum = 0
            for(local i=0; i<n; ++i) sum += fn(i)
            return sum
        }
    )SQ")), "define loop with a replaceable callback");
    auto *reduce = proto(v, _SC("reduce"));
    auto *loop_jit = reduce ? sqjit_ensure_proto(reduce) : nullptr;
    CHECK(loop_jit, "allocate loop dispatch state");
    if(loop_jit) {
        loop_jit->_eligibility = SQ_JIT_NEVER;
        CHECK(run(v, _SC("if(reduce(trapped,64)!=2016) throw 1")), "reject unsupported callback");
        const auto header = loop_jit->_first_loop.header;
        CHECK(header >= 0 && loop_jit->RejectedLoop(header), "initial callback rejected");
        CHECK(run(v, _SC("if(reduce(identity,0)!=0) throw 1")), "replace callback without heating loop");
        CHECK(!loop_jit->RejectedLoop(header), "new callback permits a fresh attempt");
    }
    ctx.threshold = 1000;
    auto *p = proto(v, _SC("identity"));
    auto *jit = p ? sqjit_ensure_proto(p) : nullptr;
    CHECK(jit, "allocate a rejected function");
    if(jit) {
        jit->_eligibility = SQ_JIT_NEVER;
        const auto tick = ctx.proto_tick;
        CHECK(run(v, _SC("if(identity(-3)!=3 || identity(4)!=4) throw 1")),
            "permanent rejection retains interpreter results");
        CHECK(ctx.proto_tick == tick + 3 && jit->_hot_count == 0,
            "cold root and two rejected calls advance backoff without reheating rejected code");
        sqjit_observe_enable(v);
        CHECK(run(v, _SC("identity(8)")), "observe a rejected call");
        SQJitObservation o{};
        CHECK(sqjit_observe_proto(p, o) && o.frame.attempts == 1 && o.compile_attempts == 0,
            "diagnostics still see rejected frames");
    }
    ctx.threshold = 1;
    CHECK(run(v, _SC(R"SQ(
        if(lower(2.0,4.0)!=2 || upper(5.0,3.0)!=5 || bounded(0.5,0.0,1.0)!=0.5) throw 1
        if(lower(5,2)!=2 || upper(2,8)!=8 || bounded(8,-1,3)!=3) throw 2
        if(typeof lower(1,1.0)!="float" || typeof upper(1.0,1)!="integer") throw 3
        if(typeof bounded(1,1.0,2.0)!="integer" || typeof inclusive(1,1.0,2.0)!="float") throw 4
        if(bounded(-1,0.0,1)!=0 || bounded(3,7,2)!=7 || bounded(9,1,2.5)!=2.5) throw 5
    )SQ")), "early returns preserve ties, selected argument tags and comparison order");
    for(auto name : {_SC("lower"), _SC("upper"), _SC("bounded")}) {
        SQJitObservation o{};
        CHECK(sqjit_observe_proto(proto(v,name), o) && o.compilation.backend == SQ_JIT_BACKEND_CPP &&
            o.direct.successes >= 2 && !o.direct.guard_failures && !o.frame.guard_failures,
            "numeric selectors accept integer and float arguments without guard churn");
    }
    CHECK(run(v, _SC(R"SQ(
        if(lower("z","a")!="a" || upper("b","z")!="z" || bounded("z","a","c")!="c") throw 6
        if(bounded(-1,0,{})!=0) throw 7
    )SQ")), "nonnumeric arguments retain comparison and short-circuit semantics");
    // These three integer keys share their initial bucket in a 32-slot
    // arena table. An unrelated tombstone must not hide a live replacement.
    CHECK(run(v, _SC(R"SQ(
        function reinsert(n) {
            local t={}, total=0, a=0, b=50, c=57
            t[a] <- 1
            t[b] <- 2
            t[c] <- 3
            for(local i=0; i<n; ++i) {
                delete t[a]
                delete t[b]
                t[c] <- i
                t[b] <- i+1
                t[a] <- i+2
                total += t[a] + t[b] + t[c]
            }
            return total
        }
        function recount(n) {
            local t={}, total=0, key="label"
            t[key] <- 0
            for(local i=0; i<n; ++i) {
                delete t[key]
                total += t.len()
                t[key] <- i
                t[key] <- i+1
                total += t.len()
            }
            return total
        }
        for(local n=1; n<=64; ++n) {
            if(reinsert(n)!=3*n*(n+1)/2) throw "colliding keys"
            if(recount(n)!=n) throw "slot count"
        }
    )SQ")), "arena reinsertion preserves colliding keys, live updates and length");
#if SQJIT_HAS_EXTERNAL_NATIVE
    for(auto name : {_SC("reinsert"), _SC("recount")}) {
        SQJitObservation o{};
        CHECK(sqjit_observe_proto(proto(v,name), o) && o.direct.successes > 0,
            "table reinsertion executes in the ARM64 arena");
    }
#endif
    sq_close(v);
}
#endif

static void check_string_methods(int &rc)
{
    SQVM *v = sq_open(64);
    if(!v) { CHECK(false, "open string method VM"); return; }
    auto &ctx = sqjit_context(v->_sharedstate);
    ctx.enabled = true;
    ctx.threshold = 1;
    ctx.trace = ctx.collect_stats = false;
    sq_pushroottable(v);
    sq_pushstring(v, _SC("methods"), -1);
    sq_getdefaultdelegate(v, OT_STRING);
    CHECK(SQ_SUCCEEDED(sq_newslot(v, -3, SQFalse)), "expose string delegate");
    sq_pop(v, 1);
    CHECK(run(v, _SC(R"SQ(
        class Tokens {
            text = "a:b:c:"
            cursor = 0
            bound = 6
            function readToken() {
                local bytes = text, i = cursor, n = bound
                while (i < n && bytes[i] != 58) ++i
                if (i >= n) throw "missing"
                local result = bytes.slice(cursor, i)
                cursor = i + 1
                return result
            }
        }
        read <- Tokens.readToken
        stream <- Tokens()
        function trim(x) { return x.strip("_") }
        if (stream.readToken()!="a" || trim("_x_")!="x") throw "warm"
    )SQ")), "compile both string helpers");
    auto *reader = proto(v, _SC("read")), *trim = proto(v, _SC("trim"));
    CHECK(reader && reader->_jit && reader->_jit->_entry && reader->_jit->_entry->HasUnloggedStores(),
        "cursor update must not be replayed by a speculative caller");
    CHECK(trim && trim->_jit && trim->_jit->_entry, "compile the trim helper");
    {
        SQObjectPtr fn, stream, out(SQInteger(17));
        auto *root = _table(v->_roottable);
        if(!root->GetStr(_SC("read"), 4, fn) || !root->GetStr(_SC("stream"), 6, stream) ||
           !v->EnterFrame(0, 1, false)) {
            CHECK(false, "prepare direct string call");
        } else {
            v->ci->_closure = fn;
            auto *s = v->_stack._vals;
            s[0] = stream;
            auto call = [&]() { return sqjit_try_execute_vm_call(v, _closure(fn), 0, 1, out); };
            {
                SQJitWriteLog pending(16, sq_vm_malloc, &ctx);
                CHECK(!call() && _integer(out) == 17, "guard before committing a speculative read");
            }
            v->temp_reg = SQTable::Create(v->_sharedstate, 0);
            s[1] = s[7] = v->temp_reg;
            CHECK(!call() && _integer(out) == 17 && sq_type(s[1]) == OT_TABLE &&
                sq_type(s[7]) == OT_TABLE && sq_type(v->temp_reg) == OT_TABLE,
                "guard before dropping the final scratch alias");
            v->temp_reg.Null(); s[1].Null(); s[7].Null();
            CHECK(call() && sq_type(out) == OT_STRING && _string(out)->_len == 1 &&
                _stringval(out)[0] == 'b' && sq_type(v->temp_reg) == OT_INTEGER &&
                _integer(v->temp_reg) == 58, "read once and preserve the last GETK temporary");
            for(int i = 1; i <= 8; ++i)
                CHECK(sq_type(s[i]) == OT_NULL, "no hidden references beyond the caller's top");
            v->LeaveFrame();
        }
    }
    {
        SQObjectPtr fn, out(SQInteger(17));
        if(!_table(v->_roottable)->GetStr(_SC("trim"), 4, fn) || !v->EnterFrame(0, 7, false)) {
            CHECK(false, "prepare direct trim call");
        } else {
            v->ci->_closure = fn;
            auto *s = v->_stack._vals;
            s[0] = v->_roottable;
            s[1] = SQString::Create(v->_sharedstate, _SC("_a_"));
            s[2] = SQInteger(18);
            auto call = [&]() { return sqjit_try_execute_vm_call(v, _closure(fn), 0, 2, out); };
            s[4] = s[5] = s[6] = SQTable::Create(v->_sharedstate, 0);
            CHECK(!call() && _integer(out) == 17 && _integer(s[2]) == 18 &&
                sq_type(s[4]) == OT_TABLE && sq_type(s[5]) == OT_TABLE && sq_type(s[6]) == OT_TABLE,
                "count all aliases across the native return slots before releasing a final owner");
            s[4].Null();
            s[5] = SQInteger(19);
            s[6] = s[1];
            CHECK(call() && sq_type(out) == OT_STRING && _string(out)->_len == 1 &&
                _stringval(out)[0] == 'a' && sq_type(v->temp_reg) == OT_INTEGER &&
                _integer(v->temp_reg) == 18 && sq_type(s[5]) == OT_NULL && sq_type(s[6]) == OT_NULL,
                "clear both native return slots even inside a larger caller frame");
            v->LeaveFrame();
        }
    }
    CHECK(run(v, _SC(R"SQ(
        if (stream.cursor!=4) throw "incorrect progress"
        local oldSlice=methods.slice, oldStrip=methods.strip, calls=0
        methods.slice=function(a,b) { ++calls; return a+b }
        methods.strip=function(chars) { ++calls; return chars }
        if (stream.readToken()!=9 || stream.cursor!=6 || trim("a")!="_" || calls!=2) throw "replacement"
        stream.cursor=0
        methods.slice=oldSlice
        methods.strip=methods.lstrip
        if (stream.readToken()!="a" || trim("_x_")!="x_") throw "alias"
        methods.strip=oldStrip
        if (trim("_y_")!="y" || calls!=2) throw "restore"
    )SQ")), "method replacement, alias and restoration use the current delegate");
    sq_close(v);
}

static void check_table_lookup(int &rc)
{
    SQVM *v = sq_open(64);
    if(!v) { CHECK(false, "open lookup VM"); return; }
    auto &ctx = sqjit_context(v->_sharedstate);
    ctx.enabled = true;
    ctx.threshold = 1;
    ctx.trace = ctx.collect_stats = false;
    CHECK(run(v, _SC(R"SQ(
        local source = null
        function retrieve(k) {
            if(source == null) source = { item = [42] }
            if(k in source) return clone source[k]
            throw k
        }
        if(retrieve("item")[0] != 42) throw "warm"
    )SQ")), "warm captured lookup");
    auto *p = proto(v, _SC("retrieve"));
    auto *entry = p && p->_jit ? p->_jit->_entry : nullptr;
    CHECK(entry && entry->_native_kind == SQ_JIT_NATIVE_TABLE_LOOKUP && entry->DirectOnly(),
        "cache hits use direct calls and misses resume in the ordinary VM");
    if(entry && entry->_native_kind == SQ_JIT_NATIVE_TABLE_LOOKUP) {
        // Recheck the recognizer with short input and with nearby variations
        // of the same branch. Never execute the altered bytecode.
        auto *code = p->_instructions;
        auto matches = [&]() {
            SQJitNative artifact;
            return sqjit_compile_specialized_proto(p, nullptr, &artifact) &&
                artifact._native_kind == SQ_JIT_NATIVE_TABLE_LOOKUP;
        };
        SQInteger count = p->_ninstructions;
        const SQInteger test = 4 + code[3]._arg1;
        for(SQInteger end = 1; end <= test+7; ++end) {
            p->_ninstructions = end;
            CHECK(!matches(), "decline incomplete initializer, hit or miss path");
        }
        p->_ninstructions = count;
        const auto jump = code[3]._arg1;
        code[3]._arg1 = std::numeric_limits<SQInt32>::max();
        CHECK(!matches(), "decline out-of-range initializer jump");
        code[3]._arg1 = jump;
        code[test+4]._arg2 = 0;
        CHECK(!matches(), "decline a different lookup key");
        code[test+4]._arg2 = 1;
        CHECK(matches(), "recognize the restored captured lookup");
    }
    {
        SQObjectPtr fn, out(SQInteger(17));
        if(!entry || !_table(v->_roottable)->GetStr(_SC("retrieve"), 8, fn) ||
           !v->EnterFrame(0, 4, false)) {
            CHECK(false, "prepare direct table lookup");
        } else {
            v->ci->_closure = fn;
            auto *s = v->Registers();
            s[0] = v->_roottable;
            s[1] = SQString::Create(v->_sharedstate, _SC("item"));
            auto call = [&]() { return sqjit_try_execute_vm_call(v, _closure(fn), 0, 2, out); };
            {
                SQJitWriteLog pending(16, sq_vm_malloc, &ctx);
                CHECK(!call() && _integer(out) == 17, "decline a speculative cache hit");
            }
            s[2] = SQTable::Create(v->_sharedstate, 0);
            s[3] = v->temp_reg = s[2];
            CHECK(!call() && _integer(out) == 17 && sq_type(s[2]) == OT_TABLE &&
                sq_type(s[3]) == OT_TABLE && sq_type(v->temp_reg) == OT_TABLE,
                "do not drop the last observable aliases of the old scratch value");
            s[2].Null(); s[3] = SQInteger(9); v->temp_reg.Null();
            CHECK(call() && sq_type(out) == OT_ARRAY && sq_type(s[2]) == OT_ARRAY &&
                _array(s[2]) == _array(out) && sq_type(s[3]) == OT_NULL &&
                sq_type(v->temp_reg) == OT_TABLE, "publish the scratch result and GET temporary");
            SQObjectPtr first = out;
            s[1] = SQString::Create(v->_sharedstate, _SC("absent"));
            CHECK(!call() && sq_type(out) == OT_ARRAY && _array(out) == _array(first) &&
                sq_type(s[2]) == OT_ARRAY && _array(s[2]) == _array(first),
                "absent lookup leaves the result and live slots alone");
            s[1] = SQString::Create(v->_sharedstate, _SC("item"));
            sq_settop(v, 2);
            CHECK(call() && sq_type(out) == OT_ARRAY && _array(out) != _array(first) &&
                sq_type(s[2]) == OT_NULL && sq_type(s[3]) == OT_NULL,
                "frameless calls must not publish copies beyond the caller's top");
            v->LeaveFrame();
        }
    }
    CHECK(run(v, _SC(R"SQ(
        local values = { item = 19 }
        function optional(k) { return k in values ? values[k] : null }
        if(optional("absent") != null || optional("item") != 19) throw "warm"
    )SQ")), "warm optional lookup");
    auto *optional = proto(v, _SC("optional"));
    {
        SQObjectPtr fn, out;
        if(!optional || !optional->_jit || !optional->_jit->_entry ||
           optional->_jit->_entry->_native_kind != SQ_JIT_NATIVE_TABLE_LOOKUP ||
           !_table(v->_roottable)->GetStr(_SC("optional"), 8, fn) ||
           !v->EnterFrame(0, 4, false)) {
            CHECK(false, "prepare compiled optional lookup");
        } else {
            v->ci->_closure = fn;
            auto *s = v->Registers();
            s[0] = v->_roottable;
            s[1] = SQString::Create(v->_sharedstate, _SC("item"));
            auto call = [&]() { return sqjit_try_execute_vm_call(v, _closure(fn), 0, 2, out); };
            CHECK(call() && sq_type(out) == OT_INTEGER && _integer(out) == 19 &&
                sq_type(s[2]) == OT_INTEGER && _integer(s[2]) == 19 && sq_type(s[3]) == OT_TABLE &&
                sq_type(v->temp_reg) == OT_BOOL && _integer(v->temp_reg),
                "optional lookup preserves the GET receiver and exchanged boolean");
            s[1] = SQString::Create(v->_sharedstate, _SC("missing"));
            v->temp_reg = SQInteger(11);
            CHECK(call() && sq_type(out) == OT_NULL && sq_type(s[2]) == OT_NULL &&
                sq_type(s[3]) == OT_NULL && sq_type(v->temp_reg) == OT_INTEGER && _integer(v->temp_reg) == 11,
                "a native miss clears both result slots and preserves the previous temporary");
            v->LeaveFrame();
        }
    }
    sq_close(v);
}

static void check_append_literal(int &rc)
{
    SQVM *v = sq_open(64);
    if(!v) { CHECK(false, "open append VM"); return; }
    auto &ctx = sqjit_context(v->_sharedstate);
    ctx.enabled = true;
    ctx.threshold = 1;
    ctx.trace = ctx.collect_stats = false;
    CHECK(run(v, _SC(R"SQ(
        rows <- []
        function putRow(x,y) { rows.append([y,x]); return this }
        putRow(1,2)
        if (rows.len()!=1 || rows[0][0]!=2) throw "first row"
    )SQ")), "warm the row method");
    auto *p = proto(v, _SC("putRow"));
    auto *jit = p ? p->_jit : NULL;
    if(!jit || !jit->_entry || jit->_entry->_native_kind != SQ_JIT_NATIVE_APPEND_LITERAL ||
       !jit->_entry->HasUnloggedStores()) {
        CHECK(false, "the fluent method needs a non-replayable append entry");
        sq_close(v);
        return;
    }

#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
    // The script root consumes one tick. A skipped direct call and its
    // interpreted frame consume one each. The next direct call may retry.
    ctx.threshold = 1000;
    const auto tick = ctx.proto_tick, hot = jit->_hot_count;
    jit->_guard_backoff_until = tick + 5;
    CHECK(run(v, _SC("putRow(3,4)")), "interpreted append during backoff");
    CHECK(ctx.proto_tick == tick + 3 && jit->_hot_count == hot + 1 && jit->_guard_backoff_until == tick + 5,
        "skipped entry still heats once and preserves the retry deadline");
    CHECK(run(v, _SC("putRow(5,6)")), "append on the retry tick");
    CHECK(ctx.proto_tick == tick + 5 && !jit->_guard_backoff_until && jit->_hot_count == hot + 1,
        "the first eligible direct call succeeds without entering a frame");
#endif

    {
        SQObjectPtr fn, rows;
        auto *root = _table(v->_roottable);
        if(!root->GetStr(_SC("putRow"), 6, fn) || !root->GetStr(_SC("rows"), 4, rows) ||
           !v->EnterFrame(0, 3, false)) {
            CHECK(false, "prepare direct append call");
        } else {
            v->ci->_closure = fn;
            auto *s = v->_stack._vals;
            s[0] = v->_roottable; s[1] = SQInteger(81); s[2] = SQInteger(82);
            SQObjectPtr out(SQInteger(9));
            auto call = [&]() { return sqjit_try_execute_vm_call(v, _closure(fn), 0, 3, out); };
            const auto n = _array(rows)->Size();
            {
                SQJitWriteLog pending(16, sq_vm_malloc, &ctx);
                CHECK(!call() && _array(rows)->Size() == n, "no append inside speculative execution");
            }
            v->temp_reg = SQTable::Create(v->_sharedstate, 0);
            s[4] = s[5] = v->temp_reg;
            CHECK(!call() && _array(rows)->Size() == n && sq_type(v->temp_reg) == OT_TABLE &&
                sq_type(s[4]) == OT_TABLE && sq_type(s[5]) == OT_TABLE && _integer(out) == 9,
                "guard all three aliases before their last owner can be released");
            v->temp_reg.Null(); s[4].Null(); s[5].Null();
            s[3] = SQInteger(77);
            CHECK(call() && sq_type(out) == OT_TABLE && _table(out) == root &&
                _array(rows)->Size() == n+1 && sq_type(v->temp_reg) == OT_INTEGER &&
                _integer(v->temp_reg) == 77 && sq_type(s[3]) == OT_NULL &&
                sq_type(s[4]) == OT_NULL && sq_type(s[5]) == OT_NULL,
                "commit once, preserve GETK temporary, and publish no hidden owners");
            v->LeaveFrame();
        }
    }
    sq_pushroottable(v);
    sq_pushstring(v, _SC("methods"), -1);
    sq_getdefaultdelegate(v, OT_ARRAY);
    CHECK(SQ_SUCCEEDED(sq_newslot(v, -3, SQFalse)), "expose array delegate");
    sq_pop(v, 1);
    CHECK(run(v, _SC(R"SQ(
        local n=rows.len(), saved=methods.append
        methods.append=function(pair) { this.push(pair[0]+1) }
        putRow(10,20)
        methods.append=saved
        putRow(30,40)
        if (rows.len()!=n+2 || rows[n]!=21 || rows[n+1][0]!=40) throw "wrong append"
    )SQ")), "replacing and restoring append uses the live delegate exactly once");
    sq_getdefaultdelegate(v, OT_ARRAY);
    CHECK(SQ_SUCCEEDED(sq_clear(v, -1)) &&
        sq_type(v->_sharedstate->_array_len_closure) == OT_NULL &&
        sq_type(v->_sharedstate->_array_append_closure) == OT_NULL &&
        sq_type(v->_sharedstate->_array_push_closure) == OT_NULL,
        "clearing the array delegate invalidates all cached methods");
    sq_pop(v, 1);
    sq_close(v);
}

int main()
{
    int rc = 0;
    check_string_methods(rc);
    check_append_literal(rc);
    check_table_lookup(rc);
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
    check_handwritten_dispatch(rc);
#endif
    entry_guard_tests(rc);
    loop_variant_tests(rc);
#if SQJIT_HAS_EXTERNAL_NATIVE
    CHECK(receiver_publication_tests_ran,"AArch64 receiver publication contracts actually execute");
    fprintf(stdout,"[coverage] executed AArch64 receiver publication contracts (scalar, final, nonfinal, ancestors)\n");
    CHECK(entry_guard_tests_ran,"AArch64 entry guard contracts actually execute");
    fprintf(stdout,"[coverage] executed AArch64 scalar loop entry guard contracts\n");
    CHECK(loop_variant_tests_ran,"AArch64 loop adaptation and lifetime contracts actually execute");
    fprintf(stdout,"[coverage] executed AArch64 loop adaptation and lifetime contracts\n");
#endif
    SQVM *v = sq_open(64);
    SQVM *other = sq_open(64);
    CHECK(v && other, "two live VMs open");
    if(!v || !other) return 1;
#if SQJIT_HAS_X64_NATIVE
    check_x64_loop_entry(v, rc);
    check_x64_baseline_arithmetic(v, rc);
    check_x64_long_branches(v, rc);
#endif
    SQJitContext &ctx = sqjit_context(v->_sharedstate);
    SQJitContext &other_ctx = sqjit_context(other->_sharedstate);
    ctx.enabled = true;
    ctx.threshold = 1;
    ctx.trace = ctx.trace_stats = false;
    other_ctx.enabled = false;
    other_ctx.threshold = 999;
    other_ctx.trace = other_ctx.trace_stats = false;
    sqjit_observe_enable(v);
    sqjit_observe_enable(other);
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
    check_native_bitwise(v, other, rc);
    check_short_counted_loops(v, rc);
    check_independent_loops(rc);
#endif
#if SQJIT_HAS_EXTERNAL_NATIVE
    check_arm_loop_entry(v, rc);
    check_arm_register_loop(v, rc);
#endif
#if SQJIT_HAS_X64_NATIVE
    check_x64_array_swap(v, other, rc);
    check_x64_array_sweep(v, other, rc);
    check_x64_local_increments(v, other, rc);
    check_x64_compound_arrays(v, other, rc);
    check_x64_indexed_reads(v, other, rc);
    check_x64_predicates(v, other, rc);
    check_x64_string_index(v, other, rc);
    check_x64_loop_transfers(v, rc);
#endif

    CHECK(run(v, _SC("function add(x) { return x + 7 }\n"
        "function guarded(a) { a[0] = a[0] + 1; a[0] = a[0] + 2; a[2] = a[2] + 3; return a[1] + 1 }\n"
        "function unsupported(x) { return typeof x }\n"
        "function accessor(x) { return x.value }\n"
        "function marker(x) { return x }\n"
        "function region(a,n) { marker(0); for(local i=0; i<n; i++) { a[0]=a[0]+1; local late=a[1]+1; } return marker(a[0]) }\n")), "define kernels");
    CHECK(run(v, _SC("if(add(4)!=11 || add(5)!=12) throw \"add\";"
        "if(unsupported(4)!=\"integer\") throw \"typeof\";"
        "if(accessor({value=7})!=7 || accessor({value=8})!=8) throw \"accessor\";"
        "local a=[0,10,0]; if(guarded(a)!=11 || a[0]!=3 || a[2]!=3) throw \"warmup\";"
        "a=[0,10,0]; if(guarded(a)!=11) throw \"direct warmup\";"
        "a=[0,\"x\",0]; if(guarded(a)!=\"x1\" || a[0]!=3 || a[2]!=3) throw \"rollback\";"
        "a=[0,10]; if(region(a,4)!=4 || a[0]!=4) throw \"loop warmup\";"
        "a=[0,\"x\"]; if(region(a,4)!=4 || a[0]!=4) throw \"loop rollback\";")), "native and fallback values/side effects");
    SQJitObservation add = {}, guard = {}, loop = {}, rejected = {}, specialized = {};
    CHECK(sqjit_observe_proto(proto(v, _SC("add")), add), "observe numeric kernel");
    CHECK(sqjit_observe_proto(proto(v, _SC("guarded")), guard), "observe write kernel");
    CHECK(sqjit_observe_proto(proto(v, _SC("region")), loop), "observe loop kernel");
    CHECK(sqjit_observe_proto(proto(v, _SC("unsupported")), rejected), "observe intentional rejection");
    CHECK(sqjit_observe_proto(proto(v, _SC("accessor")), specialized), "observe C++ specialization");
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
    const SQJitBackendKind backend = SQJIT_HAS_X64_NATIVE ? SQ_JIT_BACKEND_X64 : SQ_JIT_BACKEND_AARCH64;
    CHECK(add.compilation.compiled && add.compilation.backend == backend, "numeric kernel installs native code");
    CHECK(add.frame.successes > 0, "frame entry really executes native code");
    CHECK(add.direct.successes > 0, "direct call really executes native code");
    CHECK(guard.compilation.compiled && guard.compilation.backend == backend, "write kernel installs native code");
    CHECK(guard.frame.successes + guard.direct.successes > 0, "write kernel native success");
    if(proto(v,_SC("guarded"))->_jit->_entry->_requires_vm_frame) {
        CHECK(guard.frame.side_exits > 0 && guard.frame.guard_failures == 0 &&
            guard.direct.successes == 0,
            "late guard uses a real frame continuation without whole-function replay");
    }
    else CHECK(guard.direct.guard_failures > 0 && guard.frame.guard_failures > 0,
        "late guard fails on direct route and frame replay");
    CHECK(loop.loop_compilation.compiled && loop.loop_compilation.backend == backend, "loop region installs native code");
    CHECK(loop.loop.successes > 0 && loop.loop.guard_failures > 0, "loop executes and guard falls back");
    CHECK(rejected.compile_attempts > 0 && !rejected.compilation.compiled &&
        rejected.compilation.category == SQ_JIT_REJECT_OPCODE && rejected.compilation.ip >= 0 &&
        rejected.compilation.reason && !rejected.compilation.retryable, "unsupported opcode has structured permanent rejection");
    CHECK(!proto(v, _SC("unsupported"))->_jit->_entry, "rejection installs no artifact");
    SQObjectPtr entry_stack[MAX_FUNC_STACKSIZE];
    SQFunctionProto *add_proto = proto(v, _SC("add"));
    SQJitCompileResult invalid = sqjit_backend_compile_proto(add_proto, entry_stack, NULL, NULL);
    CHECK(!invalid && invalid.category == SQ_JIT_REJECT_INVALID_BYTECODE,
        "missing artifact rejected before native compilation");
    SQJitProto invalid_loop;
    invalid = sqjit_backend_compile_loop(add_proto, entry_stack, NULL, 0, 0,
        add_proto->_ninstructions, add_proto->_ninstructions, &invalid_loop);
    CHECK(!invalid && invalid.category == SQ_JIT_REJECT_INVALID_BYTECODE && !invalid_loop._first_loop.code,
        "loop end outside bytecode rejected without an artifact");

    SQJitCode occupied;
    occupied.SetStub((void *)stub);
    invalid = sqjit_backend_compile_loop(add_proto,entry_stack,NULL,0,0,
        add_proto->_ninstructions,add_proto->_ninstructions,&invalid_loop,&occupied);
    CHECK(!invalid && invalid.category==SQ_JIT_REJECT_INVALID_BYTECODE &&
        occupied.Entry()==(void *)stub, "explicit nonempty loop destination preserves its existing code");

    sq_setnativedebughook(v, debug_hook);
    CHECK(run(v, _SC("if(add(6)!=13) throw \"debugger\";")), "debugger preserves interpreter behavior");
    SQJitObservation debug = {};
    CHECK(sqjit_observe_proto(add_proto, debug) && debug.frame.successes == add.frame.successes &&
        debug.direct.successes == add.direct.successes, "debug hook suspends native execution");
    sq_setnativedebughook(v, NULL);
    CHECK(run(v, _SC("for(local i=0;i<40;i++) { local a=[0,\"x\",0];"
        "if(guarded(a)!=\"x1\" || a[0]!=3 || a[2]!=3) throw \"backoff rollback\"; }")),
        "guard backoff preserves rollback and replay");
    CHECK(ctx.Diagnostics().total.proto_backoffs > 0 && ctx.Diagnostics().total.proto_backoff_skips > 0,
        "repeated guard failure really enters and exercises backoff");
#elif defined(SQJIT_BACKEND_LLVM)
    CHECK(add.compilation.compiled && add.compilation.backend == SQ_JIT_BACKEND_LLVM, "LLVM scalar code installed");
    CHECK(add.frame.successes + add.direct.successes > 0, "LLVM scalar code executed");
#else
    CHECK(!add.compilation.compiled && add.compilation.backend == SQ_JIT_BACKEND_NONE, "unsupported host falls back");
#endif
    CHECK(specialized.compilation.compiled && specialized.compilation.backend == SQ_JIT_BACKEND_CPP,
        "C++ specialization is distinct from generated code");
    CHECK(specialized.frame.successes + specialized.direct.successes > 0, "C++ specialization executes");
    CHECK(ctx.proto_tick > 0 && other_ctx.proto_tick == 0 && other_ctx.loop_tick == 0,
        "hotness/backoff clocks are isolated");
    CHECK(other_ctx.enabled == false && other_ctx.threshold == 999, "runtime options are isolated");
    CHECK(other_ctx.Diagnostics().total.proto_compile_attempts == 0, "diagnostics are isolated");
    CHECK(ctx.proto_timing.attempts == (uint64_t)ctx.Diagnostics().total.proto_compile_attempts &&
        ctx.loop_timing.attempts == (uint64_t)ctx.Diagnostics().total.loop_compile_attempts,
        "timers count all attempts, including rejected plans");
    CHECK(ctx.proto_timing.ns > 0, "compile timing includes whole functions");
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
    CHECK(ctx.loop_timing.ns > 0, "compile timing includes loop regions");
#endif
    CHECK(other_ctx.proto_timing.ns == 0 && other_ctx.loop_timing.ns == 0,
        "compiler timers are isolated");
    CHECK(other_ctx.Diagnostics().total.proto_backoffs == 0, "backoff state is isolated");
    CHECK(run(other, _SC("function add(x) { return x+7 } if(add(4)!=11) throw \"other\";")), "disabled second VM interprets");
    CHECK(!proto(other, _SC("add"))->_jit, "disabled VM installs no JIT state");
    SQVM *thread = sq_newthread(v, 64);
    CHECK(thread && &sqjit_context(thread->_sharedstate) == &ctx, "coroutines share their owning context");
    sq_pop(v, 1);
    sq_close(v);
    CHECK(run(other, _SC("if(add(5)!=12) throw \"survivor\";")), "second VM survives first VM shutdown");
    sq_close(other);

    SQVM *fresh = sq_open(64);
    SQJitContext &fresh_ctx = sqjit_context(fresh->_sharedstate);
    fresh_ctx.trace_stats = false;
    CHECK(fresh_ctx.proto_tick == 0 && fresh_ctx.loop_tick == 0 && !fresh_ctx.ExistingDiagnostics(),
        "new shared state has no stale runtime state");
    fresh_ctx.enabled = false;
    CHECK(run(fresh, _SC("function diagnostic_probe(x) { return x; }")), "diagnostic prototype");
    auto diagnostic_proto = proto(fresh, _SC("diagnostic_probe"));
    CHECK(diagnostic_proto, "lookup diagnostic fixture");
    if(diagnostic_proto) {
        fresh_ctx.collect_stats = true;
        auto &diag = fresh_ctx.Diagnostics();
        std::basic_string<SQChar> long_name(SQ_JIT_DIAG_SOURCE_SIZE + 10, 'a');
        diagnostic_proto->_name = SQString::Create(fresh->_sharedstate, long_name.c_str());
        diagnostic_proto->_sourcename = diagnostic_proto->_name;

        // Retire the same address repeatedly. The profiler retains historical
        // rows, caps each detail table independently, and always counts totals.
        const SQJitCompileResult reject{false, false, SQ_JIT_BACKEND_NONE, SQ_JIT_REJECT_GUARD, 0, "guard"};
        for(SQInteger n = 0; n <= SQ_JIT_DIAG_MAX_PROTOS; ++n) {
            auto entry = sqjit_diag_get_proto(diagnostic_proto);
            auto loop = sqjit_diag_get_loop(diagnostic_proto, 0);
            CHECK((entry != NULL) == (n < SQ_JIT_DIAG_MAX_PROTOS), "prototype capacity");
            CHECK((loop != NULL) == (n < SQ_JIT_DIAG_MAX_LOOPS), "loop capacity");
            sqjit_diag_record_reject(diagnostic_proto, reject);
            if(entry) {
                CHECK(sqjit_diag_get_proto(diagnostic_proto) == entry && entry->line > 0 &&
                    entry->enters == 0 && entry->rejects == 1, "fresh prototype counters");
                CHECK(scstrlen(entry->name) == SQ_JIT_DIAG_NAME_SIZE - 1 &&
                    scstrlen(entry->source) == SQ_JIT_DIAG_SOURCE_SIZE - 1, "terminated diagnostic labels");
                entry->enters = n + 1;
            }
            if(loop) CHECK(sqjit_diag_get_loop(diagnostic_proto, 0) == loop, "stable loop lookup");
            sqjit_diag_forget_proto(diagnostic_proto);
            CHECK(!entry || (!entry->proto && entry->enters == n + 1), "retired prototype keeps counters");
            CHECK(!loop || !loop->proto, "retired loop cleared");
        }
        CHECK(diag.proto_count == SQ_JIT_DIAG_MAX_PROTOS && diag.proto_index.empty() &&
            diag.loop_count == SQ_JIT_DIAG_MAX_LOOPS && diag.site_count == SQ_JIT_DIAG_MAX_REJECT_SITES,
            "bounded detail tables and empty live index");
        CHECK(!diag.sites[0].proto && diag.sites[0].count == 1 &&
            diag.total.rejects == SQ_JIT_DIAG_MAX_PROTOS + 1 &&
            diag.total.reasons[0].count == diag.total.rejects &&
            diag.total.reject_categories[SQ_JIT_REJECT_GUARD] == diag.total.rejects,
            "retired sites keep counts and aggregate rejection totals continue past capacity");
    }
    sq_close(fresh);

    {
        SQVM *probe = sq_open(64);
        auto &timed = sqjit_context(probe->_sharedstate);
        timed.enabled = true;
        timed.threshold = 1;
        timed.trace = timed.trace_stats = timed.collect_stats = false;
        timed.trace_compile = true;
        CHECK(run(probe, _SC("function timed(x) { return x+1 } if(timed(2)!=3) throw 1")),
            "compile-only tracing preserves results");
        CHECK(timed.proto_timing.attempts > 0 && !timed.ExistingDiagnostics(),
            "compile-only tracing avoids per-entry diagnostics");
        timed.trace_compile = false;
        auto attempts = timed.proto_timing.attempts;
        CHECK(run(probe, _SC("function untraced(x) { return x+2 } if(untraced(1)!=3) throw 1")),
            "ordinary compilation preserves results");
        CHECK(timed.proto_timing.attempts == attempts && !timed.ExistingDiagnostics(),
            "untraced compilation leaves timing disabled");
        sq_close(probe);
    }

    {
        SQJitProto rejected;
        CHECK(!rejected.RejectedLoop(-1) && !rejected.RejectedLoop(2048), "fresh loop rejection map is empty");
        for(SQInteger ip = 0; ip < 2048; ip += 3) sqjit_loop_reject_header(&rejected, ip);
        for(SQInteger ip = 0; ip < 2048; ++ip)
            CHECK(rejected.RejectedLoop(ip) == (ip % 3 == 0), "branch-heavy rejection map never evicts or rejects neighboring IPs");
        // Test signed sentinels with a populated map whose first bit is set.
        // A signed division before casting would alias -1 through -7 with 0.
        for(SQInteger ip = -1; ip >= -9; --ip)
            CHECK(!rejected.RejectedLoop(ip), "negative loop header cannot alias a valid header");
        CHECK(!rejected.RejectedLoop(std::numeric_limits<SQInteger>::min()) &&
            !rejected.RejectedLoop(std::numeric_limits<SQInteger>::max()),
            "extreme signed header values are outside the rejection map");
        const size_t bytes = rejected._loop_rejected.size();
        sqjit_loop_reject_header(&rejected, -1);
        sqjit_loop_reject_header(&rejected, 0);
        CHECK(rejected._loop_rejected.size() == bytes && bytes == 256, "negative and duplicate rejections preserve compact storage");
    }

#if defined(SQJIT_BACKEND_LLVM)
    {
        SQVM *branch_vm = sq_open(64);
        SQJitContext &branch_ctx = sqjit_context(branch_vm->_sharedstate);
        branch_ctx.enabled = true; branch_ctx.precise_exits = false; branch_ctx.threshold = 1;
        branch_ctx.trace = branch_ctx.trace_stats = false;
        sqjit_observe_enable(branch_vm);
        CHECK(run(branch_vm, _SC("function branchy(n) { local x=0; while(n>0) { local kind=typeof n;"
            "if(n>0)x++; if(n>0)x++; if(n>0)x++; if(n>0)x++;"
            "if(n>0)x++; if(n>0)x++; if(n>0)x++; if(n>0)x++;"
            "if(n>0)x++; if(n>0)x++; if(n>0)x++; if(n>0)x++; n--; }"
            "return x; }"
            "function mixed_regions(n) { while(n>0) { local kind=typeof n; n--; }"
            "local a=[0]; for(local i=0;i<20;i++)a[0]=a[0]+1; return a[0]; }")),
            "define branch-heavy fallback followed by an eligible boxed loop");
        CHECK(run(branch_vm, _SC("branchy(20);")), "warm every branch and the eligible loop");
        const SQInteger failures = branch_ctx.Diagnostics().total.loop_find_failures;
        CHECK(failures > 8, "exercise more rejected branch locations than the old cache held");
        CHECK(run(branch_vm, _SC("branchy(20);")), "repeat branch-heavy function");
        CHECK(branch_ctx.Diagnostics().total.loop_find_failures == failures,
            "rejected branch locations are never reanalyzed on a subsequent call");
        CHECK(run(branch_vm, _SC("if(branchy(20)!=240 || mixed_regions(20)!=20) throw \"branch result\";")), "fallback and native loop preserve result");
        SQJitObservation branches = {};
        CHECK(sqjit_observe_proto(proto(branch_vm, _SC("mixed_regions")), branches) && branches.loop.successes > 0,
            "rejected branches do not disable an eligible neighboring loop");
        sq_close(branch_vm);
    }
#endif

    int external_releases = 0;
    {
        SQJitCode external;
        auto release = [](void *p) { ++*static_cast<int *>(p); };
        external.SetExternal((void *)stub, &external_releases, release);
        external.SetStub((void *)stub);
        CHECK(external_releases == 1, "external resource released when replaced by stub");
        external.SetExternal((void *)stub, &external_releases, release);
        external.Reset(); external.Reset();
        CHECK(external_releases == 2, "external reset releases exactly once");
        external.SetExternal((void *)stub, &external_releases, release);
    }
    CHECK(external_releases == 3, "external resource released on destruction");
    SQJitCode code;
    CHECK(!code && code.MappedSize() == 0, "empty code owns nothing");
    code.SetStub((void *)stub);
    CHECK(code.Entry() == (void *)stub && code.MappedSize() == 0, "stub is borrowed");
    const unsigned char bytes[] = {0xc3};
    CHECK(!code.Install(NULL, 1) && !code.Install(bytes, 0) && !code.Install(bytes, -1), "invalid mappings rejected");
    CHECK(!code.Install(bytes, std::numeric_limits<SQInteger>::max()), "mapping size overflow rejected");
    CHECK(code.Entry() == (void *)stub, "failed install preserves previous artifact");
    CHECK(code.Install(bytes, sizeof(bytes)) && code.MappedSize() >= sizeof(bytes), "code installs into owned mapping");
    code.SetStub((void *)stub); // Releases mapping; destructor must not unmap stub.
    code.Reset();
    CHECK(!code && code.MappedSize() == 0, "reset releases ownership");
    audit_correctness_regressions(rc);
    sort_callback_contracts(rc);
    if(!rc) puts("[OK] JIT compilation, execution, fallback and ownership contracts");
    return rc ? 1 : 0;
}
