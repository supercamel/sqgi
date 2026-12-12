#include "sqpcheader.h"
#include "sqvm.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqstdmath.h"
#include "jit/sqjit_context.h"
#include "jit/sqjit_observe.h"
#include "jit/sqjit_platform.h"
#if SQJIT_HAS_X64_NATIVE
#include "sqtable.h"
#include "sqstring.h"
#include "sqarray.h"
#include "jit/sqjit.h"
#include "jit/sqjit_write_log.h"
#include "jit/sqjit_backend_x64_emit.h"
#endif
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <limits>
#include <vector>

static int failures = 0;
#define CHECK(c,m) do { if(!(c)) { puts("FAIL: " m); ++failures; } } while(0)
static bool run(SQVM *v, const char *source)
{
    SQInteger top = sq_gettop(v);
    bool ok = SQ_SUCCEEDED(sq_compilebuffer(v, source, scstrlen(source), _SC("float-cache"), SQTrue));
    if(ok) { sq_pushroottable(v); ok = SQ_SUCCEEDED(sq_call(v, 1, SQFalse, SQTrue)); }
    if(!ok) { sq_getlasterror(v); const SQChar *message = NULL;
        if(SQ_SUCCEEDED(sq_getstring(v, -1, &message))) printf("FAIL: %s\n", message); }
    sq_settop(v, top); return ok;
}
static SQClosure *closure(SQVM *v, const char *name)
{
    SQInteger top = sq_gettop(v); SQClosure *result = NULL;
    sq_pushroottable(v); sq_pushstring(v, name, -1);
    if(SQ_SUCCEEDED(sq_get(v, -2))) { HSQOBJECT obj; sq_getstackobj(v, -1, &obj);
        if(sq_type(obj) == OT_CLOSURE) result = _closure(obj); }
    sq_settop(v, top); return result;
}
static SQJitObservation observe(SQVM *v, const char *name)
{ SQJitObservation o = {}; SQClosure *c = closure(v, name); if(c) sqjit_observe_proto(c->_function, o); return o; }
static bool call(SQVM *v, const char *name, SQInteger n, SQFloat x, SQFloat y, SQFloat &out)
{
    SQInteger top = sq_gettop(v); SQClosure *c = closure(v, name);
    if(!c) return false;
    sq_pushobject(v, SQObjectPtr(c)); sq_pushroottable(v);
    sq_pushinteger(v, n); sq_pushfloat(v, x); sq_pushfloat(v, y);
    bool ok = SQ_SUCCEEDED(sq_call(v, 4, SQTrue, SQTrue)) && sq_gettype(v, -1) == OT_FLOAT &&
        SQ_SUCCEEDED(sq_getfloat(v, -1, &out));
    sq_settop(v, top); return ok;
}

#if SQJIT_HAS_X64_NATIVE
static SQObjectPtr float_bits(uint64_t bits)
{
    SQFloat value;
    memcpy(&value, &bits, sizeof(value));
    return SQObjectPtr(value);
}

static void numeric_negation(SQVM *vm)
{
    CHECK(run(vm, "function negate_value(x) { return -x } function apply_negation(fn,x) { return fn(x) }"),
        "define negation and its caller");
    auto *negate = closure(vm, "negate_value"), *caller = closure(vm, "apply_negation");
    if(!negate || !caller) return;
    auto &ctx = sqjit_context(vm->_sharedstate);
    SQJitExecutionScope execution(ctx, vm);
    const std::vector<SQObjectPtr> integers = {SQObjectPtr(SQInteger(0)), SQObjectPtr(SQInteger(7)),
        SQObjectPtr(SQInteger(-19)), SQObjectPtr(std::numeric_limits<SQInteger>::min()),
        SQObjectPtr(std::numeric_limits<SQInteger>::max())};
    const std::vector<SQObjectPtr> floats = {SQObjectPtr(0.0), SQObjectPtr(-0.0), SQObjectPtr(-3.5),
        SQObjectPtr(std::numeric_limits<SQFloat>::infinity()), SQObjectPtr(std::numeric_limits<SQFloat>::denorm_min()),
        float_bits(UINT64_C(0x7ff0000000000042)), float_bits(UINT64_C(0xfff8000000000042))};
    for(auto *values : {&integers, &floats}) {
        std::vector<SQObjectPtr> args(caller->_function->_stacksize);
        args[0] = vm->_roottable; args[1] = negate; args[2] = values->front();
        SQJitNative leaf;
        CHECK(sqjit_backend_compile_proto(caller->_function, args.data(), caller, &leaf), "compile an inlined numeric negation");
        if(!leaf._code) continue;
        auto invoke = (SQJitNativeObjectFn)leaf._code.Entry();
        for(int dst : {1, 2}) {
            SQObjectPtr owner(SQFunctionProto::Create(vm->_sharedstate, 5, 0, 5, 0, 0, 0, 0, 0));
            auto *p = _funcproto(owner);
            p->_stacksize = 5; p->_varparams = 0; p->_bgenerator = false;
            p->_instructions[0] = SQInstruction(_OP_JCMP, 4, 3, 3, CMP_L);
            p->_instructions[1] = SQInstruction(_OP_NEG, dst, 1);
            p->_instructions[2] = SQInstruction(_OP_INCL, 3, 3, 0, 1);
            p->_instructions[3] = SQInstruction(_OP_JMP, 0, -4);
            p->_instructions[4] = SQInstruction(_OP_RETURN, 1, dst);
            SQObjectPtr frame[] = {vm->_roottable, values->front(), values->front(),
                SQObjectPtr(SQInteger(0)), SQObjectPtr(SQInteger(1))};
            SQJitNative function;
            SQJitProto region;
            CHECK(sqjit_backend_compile_proto(p, frame, nullptr, &function), "compile numeric negation inside a function");
            CHECK(sqjit_backend_compile_loop(p, frame, nullptr, 0, 0, 3, 4, &region), "compile the negation loop at OSR");
            if(!function._code || !region._first_loop.code) continue;
            auto enter = (SQJitNativeObjectFn)function._code.Entry();
            auto osr = (SQJitNativeLoopFn)region._first_loop.code.Entry();
            for(const auto &value : *values) {
                const SQInteger top = sq_gettop(vm);
                const bool enabled = ctx.enabled;
                ctx.enabled = false;
                sq_pushobject(vm, SQObjectPtr(negate)); sq_pushroottable(vm); sq_pushobject(vm, value);
                CHECK(SQ_SUCCEEDED(sq_call(vm, 2, SQTrue, SQTrue)), "interpret numeric negation");
                HSQOBJECT expected;
                sq_getstackobj(vm, -1, &expected);
                sq_settop(vm, top); ctx.enabled = enabled;
                auto matches = [&](const SQObjectPtr &result) {
                    return sq_type(result) == sq_type(expected) && (values == &integers ?
                        _integer(result) == _integer(expected) : !memcmp(&_float(result), &_float(expected), sizeof(SQFloat)));
                };
                SQObjectPtr result;
                frame[1] = value; frame[3] = SQInteger(0);
                CHECK(enter(frame, &result, nullptr) == SQ_JIT_NATIVE_RETURNED && matches(result),
                    "whole-function NEG preserves the VM result bits");
                args[2] = value;
                CHECK(invoke(args.data(), &result, caller) == SQ_JIT_NATIVE_RETURNED && matches(result),
                    "inlined NEG preserves the VM result bits");
                frame[1] = value; frame[3] = SQInteger(0);
                SQInteger next = -1;
                CHECK(osr(frame, &next, nullptr) == SQ_JIT_NATIVE_RETURNED && next == 4 && matches(frame[dst]),
                    "OSR publishes the correctly tagged result for distinct and overlapping slots");
            }
            frame[1] = vm->_roottable; frame[3] = SQInteger(0);
            SQObjectPtr out(SQInteger(93));
            CHECK(enter(frame, &out, nullptr) == SQ_JIT_NATIVE_GUARD_FAILED && _integer(out) == 93,
                "nonnumeric input guards before publishing a result");
        }
    }
    SQObjectPtr owner(SQFunctionProto::Create(vm->_sharedstate, 3, 0, 1, 0, 0, 0, 0, 0));
    auto *p = _funcproto(owner);
    p->_stacksize = 3; p->_varparams = 0; p->_bgenerator = false;
    p->_instructions[0] = SQInstruction(_OP_LOADBOOL, 1, 1);
    p->_instructions[1] = SQInstruction(_OP_NEG, 2, 1);
    p->_instructions[2] = SQInstruction(_OP_RETURN, 1, 2);
    SQObjectPtr frame[] = {vm->_roottable, SQObjectPtr(), SQObjectPtr(SQInteger(0))};
    SQJitProto invalid;
    CHECK(!sqjit_backend_compile_loop(p, frame, nullptr, 0, 0, 1, 2, &invalid),
        "a locally defined boolean cannot be lowered as integer negation");
}

static void register_math_calls(SQVM *vm)
{
    CHECK(run(vm, "function weighted_cos(x) { return 0.5*cos(x) } "
        "function weighted_sum(n,x) { local s=0.0; for(local i=0;i<n;++i) s+=0.5*cos(x); return s }"),
        "define compiled register-key calls");
    auto *fn = closure(vm, "weighted_cos"), *loop = closure(vm, "weighted_sum");
    if(!fn || !loop) return;
    auto &ctx = sqjit_context(vm->_sharedstate);
    SQJitExecutionScope scope(ctx, vm);
    const bool enabled = ctx.enabled;
    ctx.enabled = false;
    CHECK(run(vm, "if(weighted_cos(0.0)!=0.5 || weighted_sum(3,0.0)!=1.5) throw \"weighted cosine\""),
        "interpreter produces the expected math results");
    ctx.enabled = enabled;
    SQObjectPtr args[] = {vm->_roottable, SQObjectPtr(SQFloat(0))};
    SQJitNative direct;
    CHECK(sqjit_backend_compile_proto(fn->_function, args, fn, &direct), "compile from the two real arguments");
    if(direct._code) {
        auto enter = (SQJitNativeObjectFn)direct._code.Entry();
        SQObjectPtr result;
        CHECK(enter(args, &result, fn) == SQ_JIT_NATIVE_RETURNED && sq_type(result) == OT_FLOAT &&
            _float(result) == 0.5, "frameless math call uses only the caller's two slots");
    }
    auto *p = loop->_function;
    SQInteger header = -1, back = -1;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        if(p->_instructions[ip].op == _OP_JCMP) header = ip;
        if(p->_instructions[ip].op == _OP_JMP && p->_instructions[ip]._arg1 < 0) back = ip;
    }
    std::vector<SQObjectPtr> locals(p->_stacksize);
    locals[0] = vm->_roottable; locals[1] = SQInteger(3); locals[2] = SQFloat(0);
    locals[3] = SQFloat(0); locals[4] = SQInteger(0);
    SQJitProto region;
    CHECK(header >= 0 && back > header && sqjit_backend_compile_loop(p, locals.data(), loop,
        header, header, back, back + 1, &region), "compile register-key calls in the for-loop body");
    if(region._first_loop.code) {
        SQInteger next = -1;
        auto enter = (SQJitNativeLoopFn)region._first_loop.code.Entry();
        CHECK(enter(locals.data(), &next, loop) == SQ_JIT_NATIVE_RETURNED && next == back + 1 &&
            sq_type(locals[3]) == OT_FLOAT && _float(locals[3]) == 1.5, "native loop agrees with interpreter");
        locals[1] = SQInteger(0); locals[4] = SQInteger(0);
        const SQInteger callee = p->_instructions[header + 2]._arg0;
        locals[callee] = SQInteger(71);
        CHECK(enter(locals.data(), &next, loop) == SQ_JIT_NATIVE_RETURNED && next == back + 1 &&
            sq_type(locals[callee]) == OT_INTEGER && _integer(locals[callee]) == 71,
            "zero trips preserve a never-written call scratch slot and its original tag");
    }

    // Two prefixes and a late integer guard isolate key publication from function return.
    const SQInstruction body[] = {
        SQInstruction(_OP_LOADINT, 3, 1), SQInstruction(_OP_LOAD, 4, 0),
        SQInstruction(_OP_PREPCALL, 4, 4, 0, 5), SQInstruction(_OP_MOVE, 6, 1),
        SQInstruction(_OP_CALL, 4, 4, 5, 2), SQInstruction(_OP_MOD, 3, 2, 3),
        SQInstruction(_OP_RETURN, 1, 4)
    };
    SQObjectPtr owner(SQFunctionProto::Create(vm->_sharedstate, 7, 2, 3, 1, 0, 0, 0, 0));
    p = _funcproto(owner);
    auto *child = SQFunctionProto::Create(vm->_sharedstate, 1, 0, 1, 0, 1, 0, 0, 0);
    p->_functions[0] = child;
    child->_instructions[0] = SQInstruction(_OP_RETURN, 0xff);
    child->_outervalues[0] = SQOuterVar(SQObjectPtr(), SQObjectPtr(SQInteger(1)), otLOCAL);
    p->_stacksize = 7; p->_varparams = 0; p->_bgenerator = false;
    p->_literals[0] = SQString::Create(vm->_sharedstate, _SC("cos"));
    p->_literals[1] = SQInteger(1);
    std::copy(body, body + 7, p->_instructions);
    SQObjectPtr frame[] = {vm->_roottable, SQObjectPtr(SQFloat(0)), SQObjectPtr(SQInteger(2)),
        SQObjectPtr(), SQObjectPtr(), SQObjectPtr(), SQObjectPtr()};
    for(bool dual : {false, true}) {
        p->_instructions[1] = dual ? SQInstruction(_OP_DLOAD, 3, 1, 4, 0) : body[1];
        SQJitNative native;
        CHECK(sqjit_backend_compile_proto(p, frame, nullptr, &native), "compile each dominating literal load");
        if(!native._code) continue;
        auto enter = (SQJitNativeObjectFn)native._code.Entry();
        SQObjectPtr result;
        vm->temp_reg = vm->_roottable;
        CHECK(enter(frame, &result, nullptr) == SQ_JIT_NATIVE_RETURNED && sq_type(result) == OT_FLOAT &&
            _float(result) == 1.0 && sq_type(vm->temp_reg) == OT_STRING && _string(vm->temp_reg) == _string(p->_literals[0]),
            "native PREPCALL publishes the swapped-out key");
        frame[2] = SQInteger(0); result = SQInteger(91);
        vm->temp_reg = vm->_roottable;
        CHECK(enter(frame, &result, nullptr) == SQ_JIT_NATIVE_GUARD_FAILED && sq_type(result) == OT_INTEGER &&
            _integer(result) == 91 && sq_type(vm->temp_reg) == OT_TABLE && _table(vm->temp_reg) == _table(vm->_roottable),
            "a later guard restores the exact old temporary and output");
        frame[2] = SQInteger(2);
        {
            SQJitWriteLog parent(32, sq_vm_malloc, &ctx);
            CHECK(enter(frame, &result, nullptr) == SQ_JIT_NATIVE_GUARD_FAILED && ctx.active_logs == &parent &&
                _rawval(vm->temp_reg) == _rawval(vm->_roottable), "an enclosing transaction retains its temporary");
        }
        struct Witness { SQVM *vm; int releases; SQInstruction *next; } witness = {vm, 0, nullptr};
        *static_cast<Witness **>(sq_newuserdata(vm, sizeof(Witness *))) = &witness;
        sq_setreleasehook(vm, -1, [](SQUserPointer data, SQInteger) -> SQInteger {
            auto *w = *static_cast<Witness **>(data);
            ++w->releases;
            w->next = w->vm->ci ? w->vm->ci->_ip : nullptr;
            return 0;
        });
        HSQOBJECT ud;
        sq_getstackobj(vm, -1, &ud); vm->temp_reg = ud; sq_pop(vm, 1);
        CHECK(enter(frame, &result, nullptr) == SQ_JIT_NATIVE_GUARD_FAILED && witness.releases == 0 &&
            sq_type(vm->temp_reg) == OT_USERDATA, "an observable last release guards before publication");
        SQObjectPtr function(SQClosure::Create(vm->_sharedstate, p, _table(vm->_roottable)->GetWeakRef(OT_TABLE)));
        const SQInteger top = vm->_top, saved_traps = vm->_suspended_traps;
        const SQBool saved_root = vm->_suspended_root;
        for(int n = 0; n < 3; ++n) vm->Push(frame[n]);
        ctx.enabled = false;
        CHECK(vm->StartCall(_closure(function), -1, 3, top, false), "prepare interpreter replay");
        vm->_suspended_root = SQTrue; vm->_suspended_traps = 0;
        CHECK(vm->Execute(function, 3, top, result, SQTrue, SQVM::ET_RESUME_VM) && witness.releases == 1 &&
            witness.next == p->_instructions + 3 && sq_type(result) == OT_FLOAT && _float(result) == 1.0,
            "interpreter releases the guarded owner once at PREPCALL and returns the same cosine");
        vm->_suspended_root = saved_root; vm->_suspended_traps = saved_traps;
        ctx.enabled = enabled; sq_settop(vm, top);
        vm->temp_reg.Null();
        SQObjectPtr original, replacement;
        auto *root = _table(vm->_roottable);
        CHECK(root->Get(p->_literals[0], original) &&
            root->Get(SQObjectPtr(SQString::Create(vm->_sharedstate, _SC("sin"))), replacement), "load both math closures");
        root->Set(p->_literals[0], replacement);
        vm->temp_reg = SQInteger(19);
        CHECK(enter(frame, &result, nullptr) == SQ_JIT_NATIVE_GUARD_FAILED &&
            sq_type(vm->temp_reg) == OT_INTEGER && _integer(vm->temp_reg) == 19,
            "replacing the math closure invalidates the compiled call before publishing the key");
        root->Set(p->_literals[0], original);
    }
    auto declines = [&](int ip, SQInstruction replacement) {
        std::copy(body, body + 7, p->_instructions);
        p->_instructions[ip] = replacement;
        SQJitNative native;
        return !sqjit_backend_compile_proto(p, frame, nullptr, &native);
    };
    CHECK(declines(0, SQInstruction(_OP_JZ, 2, 1)), "a branch cannot bypass the literal load");
    CHECK(declines(0, SQInstruction(_OP_JZ, 2, 3)), "a branch cannot enter the matched call independently");
    CHECK(declines(1, SQInstruction(_OP_MOVE, 4, 1)), "a dynamic key is decided by the interpreter");
    CHECK(declines(3, SQInstruction(_OP_MOVE, 6, 5)), "a live read of the private receiver prevents fusion");
    CHECK(declines(6, SQInstruction(_OP_RETURN, 1, 5)), "a receiver escaping after the call prevents fusion");
    std::copy(body, body + 7, p->_instructions);
    SQJitProto cut;
    CHECK(!sqjit_backend_compile_loop(p, frame, nullptr, 1, 1, 3, 4, &cut), "a region cannot end inside call preparation");
    for(SQInteger captured : {4, 5}) {
        child->_outervalues[0]._src = captured;
        CHECK(declines(1, body[1]), "captured callees and receivers must keep their actual VM assignments");
    }
    vm->temp_reg.Null();
}

// A closure can still observe a captured local when the VM unwinds at THROW.
// Direct callers also inspect parameters published on leaving a native region.
static void conditional_exit_slots(SQVM *vm)
{
    SQJitExecutionScope scope(sqjit_context(vm->_sharedstate), vm);
    enum Storage { Parameter, Capture, Scratch };
    for(Storage storage : {Parameter, Capture, Scratch}) {
        const bool captured = storage == Capture;
        SQObjectPtr owner(SQFunctionProto::Create(vm->_sharedstate, 9, 1, storage == Parameter ? 5 : 4,
            captured ? 1 : 0, 0, 0, 0, 0));
        auto *p = _funcproto(owner);
        p->_stacksize = 5; p->_varparams = 0; p->_bgenerator = false;
        if(captured) {
            auto *child = SQFunctionProto::Create(vm->_sharedstate, 1, 0, 1, 0, 1, 0, 0, 0);
            p->_functions[0] = child;
            child->_outervalues[0] = SQOuterVar(SQObjectPtr(), SQObjectPtr(SQInteger(4)), otLOCAL);
            child->_instructions[0] = SQInstruction(_OP_RETURN, 0xff);
        }
        const SQInstruction body[] = {
            SQInstruction(_OP_JCMP, 1, 7, 2, CMP_L), SQInstruction(_OP_JZ, 3, 2),
            SQInstruction(_OP_LOADINT, 4, 11), SQInstruction(_OP_JMP, 0, 1), SQInstruction(_OP_LOADINT, 4, 17),
            SQInstruction(_OP_INCL, 2, 2, 0, 1), SQInstruction(_OP_JMP, 0, -7),
            SQInstruction(_OP_LINE), SQInstruction(_OP_THROW, 3)
        };
        std::copy(body, body + 9, p->_instructions);
        p->_literals[0] = SQFloat(1.5);
        SQObjectPtr frame[] = {vm->_roottable, SQObjectPtr(SQInteger(1)), SQObjectPtr(SQInteger(0)),
            SQObjectPtr(true), SQObjectPtr(SQInteger(81))};
        if(storage == Scratch) {
            p->_instructions[2] = SQInstruction(_OP_LOAD, 4, 0);
            p->_instructions[4] = SQInstruction(_OP_NEG, 4, 1);
            SQJitProto conditional;
            CHECK(sqjit_backend_compile_loop(p, frame, nullptr, 0, 0, 6, 8, &conditional),
                "a dead scratch may take different scalar tags on separate branches");
            if(!conditional._first_loop.code) continue;
            auto enter = (SQJitNativeLoopFn)conditional._first_loop.code.Entry();
            SQObjectPtr array(SQArray::Create(vm->_sharedstate, 0));
            SQInteger next = -1;
            frame[1] = SQInteger(0); frame[4] = array;
            CHECK(enter(frame, &next, nullptr) == SQ_JIT_NATIVE_RETURNED && next == 8 &&
                sq_type(frame[4]) == OT_ARRAY && _array(frame[4]) == _array(array),
                "zero trips preserve an owning scratch without replay");
            frame[1] = SQInteger(1); frame[3] = false;
            CHECK(enter(frame, &next, nullptr) == SQ_JIT_NATIVE_RETURNED && sq_type(frame[4]) == OT_INTEGER &&
                _integer(frame[4]) == -1, "a matched scratch tag publishes the actual integer over an old owner");
            frame[2] = SQInteger(0); frame[3] = true; frame[4] = array;
            CHECK(enter(frame, &next, nullptr) == SQ_JIT_NATIVE_GUARD_FAILED && _integer(frame[2]) == 0 &&
                sq_type(frame[4]) == OT_ARRAY && _array(frame[4]) == _array(array),
                "a different final tag over an owner replays before publishing any locals");
            frame[4] = SQInteger(37);
            CHECK(enter(frame, &next, nullptr) == SQ_JIT_NATIVE_RETURNED &&
                _integer(frame[2]) == 1 && sq_type(frame[4]) == OT_INTEGER && _integer(frame[4]) == 37,
                "a dead mixed-tag scratch with no physical owner stays private");

            // The bitwise opcode consumes 16 as an immediate. No previous
            // definition has initialized the native slot on this path.
            p->_instructions[1] = SQInstruction(_OP_LINE);
            p->_instructions[2] = SQInstruction(_OP_LOADINT, 4, 16);
            p->_instructions[3] = SQInstruction(_OP_BITW, 3, 4, 2, BW_AND);
            p->_instructions[4] = SQInstruction(_OP_LINE);
            frame[2] = SQInteger(0); frame[3] = SQInteger(0); frame[4] = array;
            SQJitProto immediate;
            CHECK(sqjit_backend_compile_loop(p, frame, nullptr, 0, 0, 6, 8, &immediate),
                "compile a folded integer in a reused scratch slot");
            if(immediate._first_loop.code) {
                auto enter_immediate = (SQJitNativeLoopFn)immediate._first_loop.code.Entry();
                CHECK(enter_immediate(frame, &next, nullptr) == SQ_JIT_NATIVE_RETURNED && next == 8 &&
                    sq_type(frame[4]) == OT_INTEGER && _integer(frame[4]) == 16,
                    "a folded scratch value replaces an old owner without replaying the loop");
            }
            p->_literals[0] = SQString::Create(vm->_sharedstate, _SC("scratch"));
            p->_instructions[4] = SQInstruction(_OP_LOAD, 4, 0);
            frame[2] = SQInteger(0); frame[4] = array;
            SQJitProto boxed;
            CHECK(sqjit_backend_compile_loop(p, frame, nullptr, 0, 0, 6, 8, &boxed),
                "compile a loop ending with a borrowed string scratch");
            if(boxed._first_loop.code) {
                auto enter_boxed = (SQJitNativeLoopFn)boxed._first_loop.code.Entry();
                frame[1] = SQInteger(0);
                CHECK(enter_boxed(frame, &next, nullptr) == SQ_JIT_NATIVE_RETURNED &&
                    sq_type(frame[4]) == OT_ARRAY && _array(frame[4]) == _array(array),
                    "a skipped non-scalar definition preserves its existing owner");
                frame[1] = SQInteger(1);
                CHECK(enter_boxed(frame, &next, nullptr) == SQ_JIT_NATIVE_GUARD_FAILED &&
                    sq_type(frame[4]) == OT_ARRAY && _array(frame[4]) == _array(array) && _integer(frame[2]) == 0,
                    "an executed non-scalar overwrite of an owner needs exact VM publication");
            }
            continue;
        }
        SQJitProto loop;
        const auto compilation = sqjit_backend_compile_loop(p, frame, nullptr, 0, 0, 6, 8, &loop);
        CHECK(compilation, "compile a parameter or captured local across a nonadjacent exit");
        if(!compilation) printf("captured=%d ip=%lld reason=%s\n", captured, (long long)compilation.ip,
            compilation.reason ? compilation.reason : "none");
        if(!loop._first_loop.code) continue;
        auto enter = (SQJitNativeLoopFn)loop._first_loop.code.Entry();
        for(bool taken : {false, true}) for(SQInteger trips : {0, 1}) {
            frame[1] = trips; frame[2] = SQInteger(0); frame[3] = taken; frame[4] = SQInteger(81);
            SQInteger next = -1;
            CHECK(enter(frame, &next, nullptr) == SQ_JIT_NATIVE_RETURNED && next == 8 &&
                sq_type(frame[4]) == OT_INTEGER && _integer(frame[4]) == (trips ? (taken ? 11 : 17) : 81),
                "zero trips preserve the old value and both executed arms publish their own value");
        }
        p->_instructions[2] = SQInstruction(_OP_LOAD, 4, 0);
        SQJitProto mixed;
        CHECK(!sqjit_backend_compile_loop(p, frame, nullptr, 0, 0, 6, 8, &mixed),
            "incompatible tags at a published exit require interpreter boxing");
    }
}

static void borrowed_exit_slots(SQVM *vm)
{
    SQJitExecutionScope scope(sqjit_context(vm->_sharedstate), vm);
    SQObjectPtr owner(SQFunctionProto::Create(vm->_sharedstate, 8, 1, 5, 0, 0, 0, 0, 0));
    auto *p = _funcproto(owner);
    p->_stacksize = 7; p->_varparams = 0; p->_bgenerator = false;
    const SQInstruction body[] = {SQInstruction(_OP_JCMP, 1, 6, 2, CMP_L),
        SQInstruction(_OP_GET, 5, 3, 2), SQInstruction(_OP_LOADINT, 6, 1),
        SQInstruction(_OP_SET, 0xff, 4, 2, 2),
        SQInstruction(_OP_LOAD, 6, 0), SQInstruction(_OP_INCL, 2, 2, 0, 1),
        SQInstruction(_OP_JMP, 0, -7), SQInstruction(_OP_RETURN, 1, 2)};
    std::copy(body, body + 8, p->_instructions);
    SQObjectPtr table(SQTable::Create(vm->_sharedstate, 1));
    SQObjectPtr pool(SQArray::Create(vm->_sharedstate, 1)), writes(SQArray::Create(vm->_sharedstate, 1));
    SQObjectPtr values[] = {SQArray::Create(vm->_sharedstate, 0), SQString::Create(vm->_sharedstate, _SC("returned"))};
    for(const auto &value : values) {
        if(sq_type(value) == OT_STRING) {
            _table(table)->NewSlot(value, SQObjectPtr(SQInteger(1)));
            p->_instructions[2] = SQInstruction(_OP_GET, 6, 0, 5);
        }
        _array(pool)->_values[0] = value;
        _array(writes)->_values[0] = SQInteger(29);
        SQObjectPtr old(SQArray::Create(vm->_sharedstate, 0));
        SQObjectPtr frame[] = {table, SQObjectPtr(SQInteger(1)), SQObjectPtr(SQInteger(0)), pool, writes, old, old};
        SQJitProto region;
        CHECK(sqjit_backend_compile_loop(p, frame, nullptr, 0, 0, 6, 7, &region),
            "compile a borrowed array or string followed by a heap write");
        if(!region._first_loop.code) continue;
        auto enter = (SQJitNativeLoopFn)region._first_loop.code.Entry();
        SQInteger next = -1;
        CHECK(enter(frame, &next, nullptr) == SQ_JIT_NATIVE_GUARD_FAILED && _integer(frame[2]) == 0 &&
            _rawval(frame[5]) == _rawval(old) && _integer(_array(writes)->_values[0]) == 29,
            "a later owner mismatch restores the already published reference and heap write");
        frame[6].Null();
        CHECK(enter(frame, &next, nullptr) == SQ_JIT_NATIVE_RETURNED && next == 7 &&
            sq_type(frame[5]) == sq_type(value) && _rawval(frame[5]) == _rawval(value) &&
            _integer(_array(writes)->_values[0]) == 0, "successful exit retains the exact borrowed value");
        SQObjectPtr weak(_array(old)->GetWeakRef(OT_ARRAY));
        old.Null();
        CHECK(sq_type(_weakref(weak)->_obj) == OT_NULL, "a later weak observer sees the displaced array die");
    }
}

static void cached_float_exit(SQVM *vm)
{
    CHECK(run(vm, "function twice_leaf(x){return x+x} "
        "function counted_floats(n,x,fn){for(local i=0.0;i<n;i=i+1.0)x=fn(x);return x}"),
        "define a counted floating-point loop with an inline callback");
    auto *loop = closure(vm, "counted_floats"), *callback = closure(vm, "twice_leaf");
    if(!loop || !callback) return;
    auto *p = loop->_function;
    SQJitExecutionScope scope(sqjit_context(vm->_sharedstate), vm);
    std::vector<SQObjectPtr> frame(p->_stacksize);
    frame[0] = vm->_roottable; frame[1] = SQFloat(3); frame[2] = SQFloat(0.375);
    frame[3] = callback; frame[4] = SQFloat(0);
    SQInteger header = -1, back = -1;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        if(p->_instructions[ip].op == _OP_JCMP) header = ip;
        if(p->_instructions[ip].op == _OP_JMP && p->_instructions[ip]._arg1 < 0) back = ip;
    }
    SQJitProto region;
    CHECK(header >= 0 && back > header && sqjit_backend_compile_loop(p, frame.data(), loop,
        header, header, back, back + 1, &region), "compile a register-cached floating-point backedge");
    if(!region._first_loop.code) return;
    auto enter = (SQJitNativeLoopFn)region._first_loop.code.Entry();
    for(int trips : {0, 1, 3}) {
        SQInteger next = -1;
        frame[1] = SQFloat(trips); frame[2] = SQFloat(0.375); frame[4] = SQFloat(0);
        CHECK(enter(frame.data(), &next, loop) == SQ_JIT_NATIVE_RETURNED && next == back + 1 &&
            sq_type(frame[2]) == OT_FLOAT && _float(frame[2]) == std::ldexp(0.375, trips),
            "the exit reads the header spill for zero and positive trip counts");
    }
}

// Compile each tag pair once, then reuse exactly that entry for every value.
// Feeding an entry raw operands makes interpreter fallback a test failure.
static void numeric_predicates(SQVM *vm)
{
    SQJitExecutionScope execution(sqjit_context(vm->_sharedstate), vm);
    const std::vector<SQObjectPtr> floats = {
        SQObjectPtr(0.0), SQObjectPtr(-0.0), SQObjectPtr(1.0), SQObjectPtr(-1.0),
        SQObjectPtr(9007199254740992.0), SQObjectPtr(std::numeric_limits<SQFloat>::denorm_min()),
        SQObjectPtr(std::numeric_limits<SQFloat>::infinity()), SQObjectPtr(-std::numeric_limits<SQFloat>::infinity()),
        float_bits(UINT64_C(0x7ff8000000000042)), float_bits(UINT64_C(0x7ff8000000000043)),
        float_bits(UINT64_C(0xfff8000000000042)), float_bits(UINT64_C(0x7ff0000000000042))
    };
    const std::vector<SQObjectPtr> integers = {SQObjectPtr(SQInteger(0)), SQObjectPtr(SQInteger(1)),
        SQObjectPtr(SQInteger(-1)), SQObjectPtr(SQInteger(9007199254740993LL)),
        SQObjectPtr(std::numeric_limits<SQInteger>::min()), SQObjectPtr(std::numeric_limits<SQInteger>::max())};
    for(bool branch : {false, true}) for(CmpOP op : {CMP_L, CMP_LE, CMP_G, CMP_GE}) {
        std::vector<SQInstruction> body;
        if(branch) {
            body.emplace_back(_OP_JCMP, 2, 2, 1, op);
            body.emplace_back(_OP_LOADBOOL, 3, 1);
            body.emplace_back(_OP_RETURN, 1, 3);
            body.emplace_back(_OP_LOADBOOL, 3, 0);
        } else body.emplace_back(_OP_CMP, 1, 2, 1, op);
        body.emplace_back(_OP_RETURN, 1, branch ? 3 : 1);
        SQObjectPtr owner(SQFunctionProto::Create(vm->_sharedstate, body.size(), 0, 3, 0, 0, 0, 0, 0));
        SQFunctionProto *proto = _funcproto(owner);
        proto->_stacksize = 4;
        proto->_varparams = 0;
        proto->_bgenerator = false;
        std::copy(body.begin(), body.end(), proto->_instructions);
        // Execute the same predicate inside a one-trip OSR region. The
        // integer loop header runs twice and must preserve a scalar temporary.
        std::vector<SQInstruction> loop = {SQInstruction(_OP_JCMP, 4, 0, 3, CMP_L)};
        if(branch) {
            loop.emplace_back(_OP_JCMP, 2, 2, 1, op);
            loop.emplace_back(_OP_LOADBOOL, 5, 1);
            loop.emplace_back(_OP_JMP, 0, 1);
            loop.emplace_back(_OP_LOADBOOL, 5, 0);
        } else loop.emplace_back(_OP_CMP, 5, 2, 1, op);
        loop.emplace_back(_OP_INCL, 3, 3, 0, 1);
        loop.emplace_back(_OP_JMP, 0, -(SQInteger)loop.size()-1);
        const SQInteger exit = loop.size();
        loop.front()._arg1 = exit - 1;
        loop.emplace_back(_OP_RETURN, 1, 5);
        SQObjectPtr region_owner(SQFunctionProto::Create(vm->_sharedstate, loop.size(), 0, 6, 0, 0, 0, 0, 0));
        auto *region = _funcproto(region_owner);
        region->_stacksize = 6;
        region->_varparams = 0;
        region->_bgenerator = false;
        std::copy(loop.begin(), loop.end(), region->_instructions);
        for(auto *left : {&floats, &integers}) for(auto *right : {&floats, &integers}) {
            SQObjectPtr frame[] = {vm->_roottable, left->front(), right->front(), SQObjectPtr()};
            SQJitNative code;
            auto compilation = sqjit_backend_compile_proto(proto, frame, nullptr, &code);
            CHECK(compilation.compiled, "numeric predicate compiles for each operand tag pair");
            if(!compilation) {
                printf("predicate form=%s op=%d types=%u/%u ip=%lld reason=%s\n",
                    branch ? "JCMP" : "CMP", (int)op, (unsigned)sq_type(frame[1]), (unsigned)sq_type(frame[2]),
                    (long long)compilation.ip, compilation.reason ? compilation.reason : "none");
                continue;
            }
            auto entry = (SQJitNativeObjectFn)code._code.Entry();
            SQObjectPtr locals[] = {vm->_roottable, left->front(), right->front(),
                SQObjectPtr(SQInteger(0)), SQObjectPtr(SQInteger(1)), SQObjectPtr(false)};
            SQJitProto jit;
            CHECK(sqjit_backend_compile_loop(region, locals, nullptr, 0, 0, exit-1, exit, &jit),
                "numeric predicate compiles at a loop header");
            if(!jit._first_loop.code) continue;
            auto loop_entry = (SQJitNativeLoopFn)jit._first_loop.code.Entry();
            // A zero-trip exit still executes the header comparison. Seeding
            // an owner distinguishes first entry from the proven-scalar backedge.
            vm->temp_reg = vm->_roottable;
            locals[3] = SQInteger(1);
            locals[5] = true;
            SQInteger zero_trip_exit = -1;
            CHECK(loop_entry(locals, &zero_trip_exit, nullptr) == SQ_JIT_NATIVE_RETURNED &&
                zero_trip_exit == exit && sq_type(locals[5]) == OT_BOOL && _integer(locals[5]) &&
                sq_type(vm->temp_reg) == OT_BOOL && !_integer(vm->temp_reg),
                "zero-trip integer header publishes false over an owner and skips the body");
            for(const auto &a : *left) for(const auto &b : *right) {
                frame[1] = a;
                frame[2] = b;
                vm->temp_reg = SQInteger(123);
                SQObjectPtr expected, out;
                CHECK(vm->CMP_OP(op, a, b, expected), "VM comparison succeeds");
                CHECK(entry(frame, &out, nullptr) == SQ_JIT_NATIVE_RETURNED &&
                    sq_type(out) == OT_BOOL && _integer(out) == _integer(expected), "native predicate agrees with VM");
                const bool writes_temp = branch && (left == &floats || right == &floats);
                auto correct_temp = [&]() {
                    return writes_temp ? sq_type(vm->temp_reg) == OT_BOOL && _integer(vm->temp_reg) == _integer(expected) :
                        sq_type(vm->temp_reg) == OT_INTEGER && _integer(vm->temp_reg) == 123;
                };
                CHECK(correct_temp(), "whole-function predicate has the VM temporary semantics");
                vm->temp_reg = SQInteger(123);
                locals[1] = a;
                locals[2] = b;
                locals[3] = SQInteger(0);
                locals[5] = !_integer(expected);
                SQInteger next = -1;
                CHECK(loop_entry(locals, &next, nullptr) == SQ_JIT_NATIVE_RETURNED && next == exit &&
                    _integer(locals[3]) == 1 && sq_type(locals[5]) == OT_BOOL &&
                    _integer(locals[5]) == _integer(expected) && correct_temp(),
                    "native backedge publishes the VM result and preserves the operand tags");
                CHECK(sq_type(locals[1]) == sq_type(a) && _rawval(locals[1]) == _rawval(a) &&
                    sq_type(locals[2]) == sq_type(b) && _rawval(locals[2]) == _rawval(b),
                    "mixed comparison keeps both original loop operands");
            }
        }
    }
}

// The backedge targets LOADINT, while OSR starts at the following JCMP.
// Both successors read the bound and the body overwrites its slot each trip.
static void literal_comparison_header(SQVM *vm)
{
    const SQInstruction body[] = {
        SQInstruction(_OP_LOADINT, 3, -3), SQInstruction(_OP_JCMP, 3, 4, 1, CMP_L),
        SQInstruction(_OP_ADD, 2, 3, 2), SQInstruction(_OP_LOADINT, 3, 73),
        SQInstruction(_OP_INCL, 1, 1, 0, 1), SQInstruction(_OP_JMP, 0, -6),
        SQInstruction(_OP_ADD, 2, 3, 2), SQInstruction(_OP_RETURN, 1, 2)
    };
    SQObjectPtr owner(SQFunctionProto::Create(vm->_sharedstate, 8, 0, 4, 0, 0, 0, 0, 0));
    auto *proto = _funcproto(owner);
    proto->_stacksize = 4;
    proto->_varparams = 0;
    proto->_bgenerator = false;
    std::copy(body, body + 8, proto->_instructions);
    SQObjectPtr function(SQClosure::Create(vm->_sharedstate, proto, _table(vm->_roottable)->GetWeakRef(OT_TABLE)));
    auto &ctx = sqjit_context(vm->_sharedstate);
    SQJitExecutionScope execution(ctx, vm);
    SQObjectPtr frame[] = {vm->_roottable, SQObjectPtr(SQInteger(-5)), SQObjectPtr(SQInteger(21)), SQObjectPtr(SQInteger(-3))};
    SQJitNative code;
    SQJitProto loop;
    CHECK(sqjit_backend_compile_proto(proto, frame, _closure(function), &code), "compile counted function with a live bound");
    CHECK(sqjit_backend_compile_loop(proto, frame, _closure(function), 0, 1, 5, 6, &loop),
        "compile counted region with a live bound");
    if(!code._code || !loop._first_loop.code) return;
    auto entry = (SQJitNativeObjectFn)code._code.Entry();
    auto osr = (SQJitNativeLoopFn)loop._first_loop.code.Entry();
    for(SQInteger start : {-9, -4, -3, 0}) {
        const SQInteger top = sq_gettop(vm);
        const bool enabled = ctx.enabled;
        ctx.enabled = false;
        sq_pushobject(vm, function); sq_pushroottable(vm);
        sq_pushinteger(vm, start); sq_pushinteger(vm, 21); sq_pushinteger(vm, 73);
        SQInteger expected = 0;
        CHECK(SQ_SUCCEEDED(sq_call(vm, 4, SQTrue, SQTrue)) && SQ_SUCCEEDED(sq_getinteger(vm, -1, &expected)),
            "interpret the counted bytecode");
        sq_settop(vm, top);
        ctx.enabled = enabled;
        for(bool owning : {false, true}) for(bool region : {false, true}) {
            frame[1] = start; frame[2] = SQInteger(21); frame[3] = SQInteger(region ? -3 : 73);
            vm->temp_reg = owning ? vm->_roottable : SQObjectPtr(SQInteger(42));
            SQObjectPtr out;
            SQInteger next = -1;
            if(region) {
                CHECK(osr(frame, &next, _closure(function)) == SQ_JIT_NATIVE_RETURNED && next == 6 &&
                    sq_type(frame[3]) == OT_INTEGER && _integer(frame[3]) == -3 &&
                    sq_type(frame[2]) == OT_INTEGER && _integer(frame[2]) - 3 == expected &&
                    _integer(frame[1]) == std::max<SQInteger>(start, -3), "OSR restores the live bound on exit");
            } else CHECK(entry(frame, &out, _closure(function)) == SQ_JIT_NATIVE_RETURNED &&
                sq_type(out) == OT_INTEGER && _integer(out) == expected, "both comparison successors see the literal");
            CHECK(owning ? (sq_type(vm->temp_reg) == OT_BOOL && _integer(vm->temp_reg) == (start < -3)) :
                (sq_type(vm->temp_reg) == OT_INTEGER && _integer(vm->temp_reg) == 42),
                "only the first comparison replaces an owning temporary, even on a zero-trip loop");
        }
    }
}

// A jump to JCMP can bring a different right operand than the adjacent LOADINT.
static void joined_comparison_bound(SQVM *vm)
{
    SQObjectPtr owner(SQFunctionProto::Create(vm->_sharedstate, 5, 0, 5, 0, 0, 0, 0, 0));
    auto *proto = _funcproto(owner);
    proto->_stacksize = 5;
    proto->_varparams = 0;
    proto->_bgenerator = false;
    proto->_instructions[0] = SQInstruction(_OP_JZ, 4, 1);
    proto->_instructions[1] = SQInstruction(_OP_LOADINT, 3, -3);
    proto->_instructions[2] = SQInstruction(_OP_JCMP, 3, 1, 1, CMP_L);
    proto->_instructions[3] = SQInstruction(_OP_ADD, 2, 3, 2);
    proto->_instructions[4] = SQInstruction(_OP_RETURN, 1, 2);
    SQJitExecutionScope execution(sqjit_context(vm->_sharedstate), vm);
    SQObjectPtr frame[] = {vm->_roottable, SQObjectPtr(SQInteger(1)), SQObjectPtr(SQInteger(21)),
        SQObjectPtr(SQInteger(9)), SQObjectPtr(true)};
    SQJitNative code;
    CHECK(sqjit_backend_compile_proto(proto, frame, nullptr, &code), "compile a comparison with independent predecessors");
    if(!code._code) return;
    auto entry = (SQJitNativeObjectFn)code._code.Entry();
    for(bool load_literal : {false, true}) {
        frame[4] = load_literal;
        vm->temp_reg = vm->_roottable;
        SQObjectPtr out;
        CHECK(entry(frame, &out, nullptr) == SQ_JIT_NATIVE_RETURNED && sq_type(out) == OT_INTEGER &&
            _integer(out) == (load_literal ? 21 : 30) && sq_type(vm->temp_reg) == OT_BOOL &&
            _integer(vm->temp_reg) == !load_literal, "JCMP uses the bound supplied by its incoming edge");
    }
}

// Only the jump at 2 reaches 7. The intervening arm reuses slot 3 for
// a boolean and returns without ever reaching the integer return.
static void returning_sibling(SQVM *vm)
{
    CHECK(run(vm, R"SQ(
        function sibling_float(c,x) {
            local r=x
            if(c) r=x+1
            else {
                r=x+1.5
                if(r>0.0) return 1
                return 2
            }
            return r
        }
        for(local i=0;i<8;i++) {
            local a=sibling_float(1,42)
            if(typeof a!="integer" || a!=43 || sibling_float(0,42)!=1 || sibling_float(0,-3)!=2)
                throw "wrong representation after float branch"
        }
    )SQ"), "a float in a returning branch cannot change another arm's integer return");
    CHECK(observe(vm,"sibling_float").direct.successes>0, "float sibling executes natively");
    const SQInstruction body[] = {
        SQInstruction(_OP_JZ,1,2), SQInstruction(_OP_MOVE,3,2), SQInstruction(_OP_JMP,0,4),
        SQInstruction(_OP_EQ,3,1,2), SQInstruction(_OP_JZ,3,1),
        SQInstruction(_OP_RETURN,1,1), SQInstruction(_OP_RETURN,1,2), SQInstruction(_OP_RETURN,1,3)
    };
    SQObjectPtr owner(SQFunctionProto::Create(vm->_sharedstate, 8, 0, 3, 0, 0, 0, 0, 0));
    auto *p = _funcproto(owner);
    p->_stacksize = 4; p->_varparams = 0; p->_bgenerator = false;
    std::copy(body,body+8,p->_instructions);
    SQJitExecutionScope execution(sqjit_context(vm->_sharedstate), vm);
    SQObjectPtr frame[] = {vm->_roottable, SQObjectPtr(SQInteger(1)), SQObjectPtr(SQInteger(27)), SQObjectPtr()};
    for(bool scalar : {false,true}) {
        SQJitNative code;
        code._scalarized = scalar;
        CHECK(sqjit_backend_compile_proto(p, frame, nullptr, &code), "compile disjoint branch temporaries");
        if(!code._code) continue;
        auto enter = (SQJitNativeObjectFn)code._code.Entry();
        for(SQInteger flag : {1,0}) {
            frame[1] = flag;
            SQObjectPtr out;
            CHECK(enter(frame,&out,nullptr)==SQ_JIT_NATIVE_RETURNED && sq_type(out)==OT_INTEGER &&
                _integer(out)==27, "a returning sibling cannot change a live integer to boolean");
        }
    }
}

static void literal_at_region_exit(SQVM *vm)
{
    SQObjectPtr owner(SQFunctionProto::Create(vm->_sharedstate, 3, 0, 3, 0, 0, 0, 0, 0));
    auto *proto = _funcproto(owner);
    proto->_stacksize = 3;
    proto->_varparams = 0;
    proto->_bgenerator = false;
    proto->_instructions[0] = SQInstruction(_OP_LOADINT, 2, -17);
    proto->_instructions[1] = SQInstruction(_OP_ADD, 2, 2, 1);
    proto->_instructions[2] = SQInstruction(_OP_RETURN, 1, 2);
    SQJitExecutionScope execution(sqjit_context(vm->_sharedstate), vm);
    SQObjectPtr frame[] = {vm->_roottable, SQObjectPtr(SQInteger(5)), SQObjectPtr(SQInteger(99))};
    SQJitProto loop;
    CHECK(sqjit_backend_compile_loop(proto, frame, nullptr, 0, 0, 0, 1, &loop), "compile a region ending at LOADINT");
    if(!loop._first_loop.code) return;
    SQInteger next = -1;
    auto enter = (SQJitNativeLoopFn)loop._first_loop.code.Entry();
    CHECK(enter(frame, &next, nullptr) == SQ_JIT_NATIVE_RETURNED && next == 1 &&
        sq_type(frame[2]) == OT_INTEGER && _integer(frame[2]) == -17,
        "the next interpreter instruction sees the literal written at the native region boundary");
}

static void three_way_predicates(SQVM *vm)
{
    // Three-way CMP produces an integer. JCMP tests that integer for
    // truthiness and publishes it to temp_reg, including for integer inputs.
    SQJitExecutionScope execution(sqjit_context(vm->_sharedstate), vm);
    for(bool branch : {false, true}) {
        SQInstruction body[] = {
            branch ? SQInstruction(_OP_JCMP, 2, 2, 1, CMP_3W) : SQInstruction(_OP_CMP, 3, 2, 1, CMP_3W),
            branch ? SQInstruction(_OP_LOADBOOL, 3, 1) : SQInstruction(_OP_RETURN, 1, 3),
            SQInstruction(_OP_RETURN, 1, 3), SQInstruction(_OP_LOADBOOL, 3, 0), SQInstruction(_OP_RETURN, 1, 3)
        };
        const SQInteger size = branch ? 5 : 2;
        SQObjectPtr owner(SQFunctionProto::Create(vm->_sharedstate, size, 0, 3, 0, 0, 0, 0, 0));
        auto *proto = _funcproto(owner);
        proto->_stacksize = 4;
        proto->_varparams = 0;
        proto->_bgenerator = false;
        std::copy(body, body + size, proto->_instructions);
        for(const auto &one : {SQObjectPtr(SQInteger(1)), SQObjectPtr(SQFloat(1))}) {
            SQObjectPtr frame[] = {vm->_roottable, one, SQObjectPtr(SQInteger(2)), SQObjectPtr()};
            SQJitNative code;
            auto result = sqjit_backend_compile_proto(proto, frame, nullptr, &code);
            if(!result) { CHECK(!code._code, "declined three-way predicate leaves no partial machine code"); continue; }
            SQObjectPtr out;
            auto entry = (SQJitNativeObjectFn)code._code.Entry();
            CHECK(entry(frame, &out, nullptr) == SQ_JIT_NATIVE_RETURNED &&
                (branch ? sq_type(out) == OT_BOOL && _integer(out) && sq_type(vm->temp_reg) == OT_INTEGER &&
                    _integer(vm->temp_reg) == -1 : sq_type(out) == OT_INTEGER && _integer(out) == -1),
                "three-way comparisons retain their integer ordering");
        }
    }
}

// The first native branch publishes before a later modulo can guard out.
// Retry the original bytecode with a userdata that observes its final drop.
static void comparison_replay(SQVM *vm)
{
    auto &ctx = sqjit_context(vm->_sharedstate);
    SQJitExecutionScope execution(ctx, vm);
    const SQInstruction body[] = {
        SQInstruction(_OP_JCMP, 2, 2, 1, CMP_L),
        SQInstruction(_OP_MOD, 4, 3, 3), SQInstruction(_OP_RETURN, 1, 4),
        SQInstruction(_OP_LOADINT, 4, 7), SQInstruction(_OP_RETURN, 1, 4)
    };
    SQObjectPtr owner(SQFunctionProto::Create(vm->_sharedstate, 5, 0, 4, 0, 0, 0, 0, 0));
    auto *proto = _funcproto(owner);
    proto->_stacksize = 5;
    proto->_varparams = 0;
    proto->_bgenerator = false;
    std::copy(body, body + 5, proto->_instructions);
    for(bool floating : {false, true}) {
        SQObjectPtr frame[] = {vm->_roottable, floating ? SQObjectPtr(1.5) : SQObjectPtr(SQInteger(1)),
            SQObjectPtr(SQInteger(3)), SQObjectPtr(SQInteger(1)), SQObjectPtr()};
        SQJitNative code;
        CHECK(sqjit_backend_compile_proto(proto, frame, nullptr, &code), "compile comparison before a late guard");
        if(!code._code) continue;
        auto entry = (SQJitNativeObjectFn)code._code.Entry();
        SQObjectPtr out;
        vm->temp_reg = vm->_roottable;
        frame[3] = SQInteger(0);
        CHECK(entry(frame, &out, nullptr) == SQ_JIT_NATIVE_GUARD_FAILED &&
            sq_type(vm->temp_reg) == OT_TABLE && _rawval(vm->temp_reg) == _rawval(vm->_roottable),
            "later guard restores the exact original owner");
        frame[3] = SQInteger(1);
        {
            SQJitWriteLog parent(64, sq_vm_malloc, &ctx);
            CHECK(entry(frame, &out, nullptr) == SQ_JIT_NATIVE_GUARD_FAILED && sq_type(vm->temp_reg) == OT_TABLE &&
                ctx.active_logs == &parent, "nested attempt leaves the enclosing transaction intact");
        }
        CHECK(entry(frame, &out, nullptr) == SQ_JIT_NATIVE_RETURNED && sq_type(vm->temp_reg) == OT_BOOL &&
            _integer(vm->temp_reg) == 1, "owning temporary is replaced on the first taken condition");

        struct Witness { SQVM *vm; int releases; SQInstruction *next; } witness = {vm, 0, nullptr};
        *static_cast<Witness **>(sq_newuserdata(vm, sizeof(Witness *))) = &witness;
        sq_setreleasehook(vm, -1, [](SQUserPointer data, SQInteger) -> SQInteger {
            auto *w = *static_cast<Witness **>(data);
            ++w->releases;
            w->next = w->vm->ci ? w->vm->ci->_ip : nullptr;
            return 0;
        });
        HSQOBJECT userdata;
        sq_getstackobj(vm, -1, &userdata);
        vm->temp_reg = userdata;
        sq_pop(vm, 1);
        CHECK(entry(frame, &out, nullptr) == SQ_JIT_NATIVE_GUARD_FAILED && witness.releases == 0 &&
            sq_type(vm->temp_reg) == OT_USERDATA, "native guard preserves a sole owner and its hook");
        // Re-enter at the same bytecode, as after a failed OSR guard. A
        // fresh sq_call would replace temp_reg with the closure on VM entry.
        SQObjectPtr function(SQClosure::Create(vm->_sharedstate, proto, _table(vm->_roottable)->GetWeakRef(OT_TABLE)));
        const SQInteger top = vm->_top;
        for(int n=0; n<4; ++n) vm->Push(frame[n]);
        const bool enabled = ctx.enabled;
        ctx.enabled = false;
        CHECK(vm->StartCall(_closure(function), -1, 4, top, false), "prepare an interpreter frame for replay");
        const SQBool saved_root = vm->_suspended_root;
        const SQInteger saved_traps = vm->_suspended_traps;
        vm->_suspended_root = SQTrue;
        vm->_suspended_traps = 0;
        CHECK(vm->Execute(function, 4, top, out, SQTrue, SQVM::ET_RESUME_VM) && witness.releases == 1 &&
            witness.next == proto->_instructions + 1 &&
            sq_type(out) == OT_INTEGER && _integer(out) == 0, "interpreter resumes and releases the owner once");
        vm->_suspended_root = saved_root;
        vm->_suspended_traps = saved_traps;
        ctx.enabled = enabled;
        sq_settop(vm, top);
        vm->temp_reg.Null();
    }
}

static void comparison_after_store(SQVM *vm)
{
    CHECK(run(vm, "function compare_store(row,x,y,d) { row[0]=7; if(x<y) return d%d; return 9; }"),
        "define a comparison after a heap write");
    auto *c = closure(vm, "compare_store");
    if(!c) return;
    auto &ctx = sqjit_context(vm->_sharedstate);
    SQJitExecutionScope execution(ctx, vm);
    std::vector<SQObjectPtr> frame(c->_function->_stacksize);
    frame[0] = vm->_roottable;
    frame[1] = SQArray::Create(vm->_sharedstate, 1);
    auto &cell = _array(frame[1])->_values[0];
    cell = SQInteger(11);
    frame[2] = SQFloat(1.5);
    frame[3] = SQInteger(2);
    frame[4] = SQInteger(1);
    SQJitNative code;
    CHECK(sqjit_backend_compile_proto(c->_function, frame.data(), c, &code), "compile heap store before mixed JCMP");
    if(!code._code) return;
    auto entry = (SQJitNativeObjectFn)code._code.Entry();
    SQObjectPtr out;
    vm->temp_reg = vm->_roottable;
    frame[4] = SQInteger(0);
    CHECK(entry(frame.data(), &out, c) == SQ_JIT_NATIVE_GUARD_FAILED && _integer(cell) == 11 &&
        sq_type(vm->temp_reg) == OT_TABLE, "a late guard restores both the heap cell and comparison temporary");
    frame[4] = SQInteger(1);
    {
        SQJitWriteLog parent(64, sq_vm_malloc, &ctx);
        CHECK(entry(frame.data(), &out, c) == SQ_JIT_NATIVE_GUARD_FAILED && _integer(cell) == 11 &&
            ctx.active_logs == &parent, "an enclosing journal prevents a partial comparison commit");
    }
    CHECK(entry(frame.data(), &out, c) == SQ_JIT_NATIVE_RETURNED && sq_type(out) == OT_INTEGER &&
        _integer(out) == 0 && _integer(cell) == 7 && sq_type(vm->temp_reg) == OT_BOOL && _integer(vm->temp_reg),
        "heap and comparison updates commit together");
}

static void inlined_comparison_owner(SQVM *vm)
{
    CHECK(run(vm, "function int_leaf(x) { if(x<0) return 3; return 7 } "
        "function caller(f,x) { return f(x)+1 }"), "define a conditional leaf and its caller");
    auto *caller = closure(vm, "caller"), *leaf = closure(vm, "int_leaf");
    if(!caller || !leaf) return;
    SQJitExecutionScope execution(sqjit_context(vm->_sharedstate), vm);
    std::vector<SQObjectPtr> frame(caller->_function->_stacksize);
    frame[0] = vm->_roottable;
    frame[1] = leaf;
    frame[2] = SQInteger(-1);
    SQJitNative code;
    CHECK(sqjit_backend_compile_proto(caller->_function, frame.data(), caller, &code),
        "native caller inlines the integer comparison");
    if(!code._code) return;
    auto entry = (SQJitNativeObjectFn)code._code.Entry();
    SQObjectPtr out;
    vm->temp_reg = SQInteger(12);
    CHECK(entry(frame.data(), &out, caller) == SQ_JIT_NATIVE_RETURNED && sq_type(out) == OT_INTEGER &&
        _integer(out) == 4 && sq_type(vm->temp_reg) == OT_INTEGER && _integer(vm->temp_reg) == 12,
        "inlined comparison leaves a scalar temporary in place");
    int releases = 0;
    *static_cast<int **>(sq_newuserdata(vm, sizeof(int *))) = &releases;
    sq_setreleasehook(vm, -1, [](SQUserPointer data, SQInteger) -> SQInteger { ++**static_cast<int **>(data); return 0; });
    HSQOBJECT user;
    sq_getstackobj(vm, -1, &user);
    vm->temp_reg = user;
    sq_pop(vm, 1);
    CHECK(entry(frame.data(), &out, caller) == SQ_JIT_NATIVE_GUARD_FAILED &&
        sq_type(vm->temp_reg) == OT_USERDATA && releases == 0,
        "inlined integer branch guards before an observable drop");
    vm->temp_reg.Null();
    CHECK(releases == 1, "the displaced temporary retained exactly one owner");
}

static void register_copies()
{
    // Execute parallel copies, including cycles, shared sources and memory
    // sources. Raw bits must survive even for signed zero and NaN payloads.
    const uint64_t raw[] = {UINT64_C(0x3ff4000000000000), UINT64_C(0x8000000000000000),
        UINT64_C(0x7ff8000000000042), UINT64_C(0x7ff0000000000000),
        UINT64_C(0xfff0000000000000), UINT64_C(0x0000000000000001)};
    constexpr int count = SQJitNativeCodeBuffer::FLOAT_REGISTERS;
    for(int mode=0; mode<3; ++mode) {
        int permutation[] = {0,1,2,3};
        do {
            for(int output=0; output<count; ++output) {
                SQJitNativeCodeBuffer buf; buf.cache_floats = true;
                for(int n=0; n<3; ++n) buf.pinned_slots[n] = -1;
                CHECK(sqjit_native_emit_push_rbp(&buf) && sqjit_native_emit_mov_rbp_rsp(&buf) &&
                    sqjit_native_emit_sub_rsp_i32(&buf, 512), "floating probe frame");
                for(int n=0; n<count; ++n) {
                    SQFloat value; memcpy(&value, &raw[n], sizeof(value));
                    CHECK(sqjit_native_emit_mov_local_float_const(&buf, 8+n, value), "seed floating registers");
                }
                if(mode == 1) {
                    CHECK(sqjit_native_emit_copy_float(&buf, 8+count, 8) &&
                        sqjit_native_emit_mov_mem_imm32(&buf, 8, 123) &&
                        sqjit_native_emit_copy_float(&buf, 8, 8+count), "integer overwrite detaches one floating alias");
                    CHECK(sqjit_native_emit_copy_float(&buf, 10, 8), "shared source during parallel copy");
                }
                if(mode == 2) CHECK(sqjit_native_flush_float_cache(&buf, 9), "mixed register and memory input");
                std::vector<SQInteger> slots;
                // Rotate the extra SysV registers into the four-way permutation.
                for(int n=4; n<count; ++n) slots.push_back(8+n);
                for(int n : permutation) slots.push_back(8+n);
                CHECK(sqjit_native_reconcile_float_registers(&buf, slots), "parallel register reconciliation");
                CHECK(sqjit_native_emit_mov_xmm0_local_float(&buf, 8+output) &&
                    sqjit_native_emit_mov_rsp_rbp(&buf) && sqjit_native_emit_pop_rbp(&buf) &&
                    sqjit_native_emit_ret(&buf), "return floating bits");
                SQJitCode code; CHECK(code.Install(buf.Bytes(), buf.size), "install register probe");
                if(code) {
                    SQFloat value = ((SQFloat (*)())code.Entry())(); uint64_t bits;
                    memcpy(&bits, &value, sizeof(bits));
                    CHECK(bits == raw[mode == 1 && output == 2 ? 0 : output], "parallel copies preserve raw values and aliases");
                }
            }
        } while(std::next_permutation(permutation, permutation+4));
    }
}
#endif

int main()
{
#if SQJIT_HAS_X64_NATIVE
    register_copies();
#endif
    std::vector<SQFloat> reference;
    for(int enabled=0; enabled<2; ++enabled) {
        SQVM *v = sq_open(1024); auto &ctx = sqjit_context(v->_sharedstate);
        ctx.enabled = enabled != 0; ctx.threshold = 1; sqjit_observe_enable(v);
        sq_pushroottable(v); sqstd_register_mathlib(v); sq_pop(v, 1);
        CHECK(run(v, R"SQ(
            function identity(x) { return x }
            function blend(x,y) { return x*0.75+y }
            function divided(x,y) { return (x-y)/(y+1.0) }
            function choose(x,y,flag) { if(flag) { x=x-y; return x*0.5 } return y+x*0.25 }
            function barrier(x) { return typeof x }
            function chain(n,x,y) { for(local i=0;i<n;i++) x=blend(x,i%11)+y; return x }
            function region(n,x,y) { barrier(0); for(local i=0;i<n;i++) x=blend(x,i%11)+y; return x }
            function swap(n,x,y) { for(local i=0;i<n;i++) { local old=x; x=identity(y); y=old; } return x }
            function rotate(n,x,y) {
                local z=0.125;
                for(local i=0;i<n;i++) { local old=x; x=identity(y); y=z; z=old; }
                return x+y*0.5+z*0.25;
            }
            function original(n,x,y) {
                local sum=0.0;
                for(local i=0;i<n;i++) { local old=x; local copy=divided(x,y); sum+=x+old+copy; x=blend(x,0.125); }
                return sum+x;
            }
            function branches(n,x,y) {
                for(local i=0;i<n;i++) { if(i%3==0) x=choose(x,y,true); else x=choose(x,y,false); }
                return x;
            }
            function pressure(n,x,y) {
                local a=x,b=y,c=0.125,d=0.25,e=0.375,f=0.5,g=0.625,h=0.75;
                for(local i=0;i<n;i++) {
                    a=blend(a,b); b=blend(b,c); c=blend(c,d); d=blend(d,e);
                    e=blend(e,f); f=blend(f,g); g=blend(g,h); h=blend(h,a)*0.25;
                }
                return a+b*0.5+c*0.25+d*0.125+e*0.0625+f*0.03125+g*0.015625+h;
            }
            function cascade(n,x,y) {
                local a=0.0,b=0.5,c=-0.125,d=y,total=0.0
                for(local i=0;i<n;i++) {
                    for(local j=0;j<3;j++) {
                        local k=(i+j)%7
                        local u=(k+x)*0.25+a, saved=u
                        a=u*0.5-b
                        b=(x-u)*0.125
                        local v=(u-c)/(k+1.0)
                        c=d-v*0.25
                        d=saved*0.125+v
                        total+=v*v
                    }
                }
                return total+a+b+c+d
            }
            function helpers(n,x,y) { for(local i=0;i<n;i++) x=blend(x,y)+cos(y); return x }
            function nested(n,x,y) { for(local i=0;i<n;i++) for(local j=0;j<3;j++) x=blend(x,y); return x }
            function continuing(n,x,y) {
                for(local i=0;i<n;i++) { if(i%3==0) {x=blend(x,y); continue;} x=blend(y,x); }
                return x;
            }
            function breaking(n,x,y) { for(local i=0;i<n;i++) { if(i==9) break; x=blend(x,y); } return x }
            function early(n,x,y) { for(local i=0;i<n;i++) {x=blend(x,y); if(i==9) return x;} return y }
            function sequential(n,x,y) {
                for(local i=0;i<n;i++) x=blend(x,y);
                for(local i=0;i<n;i++) y=blend(y,x);
                return x+y;
            }
            function escape_count(n,x,y) {
                barrier(0);
                local hits=0.0;
                for(local i=0;i<n;i++) {
                    local z=x, j=0;
                    while(j<8 && z*z<=4.0) { z=z*z+y; ++j; }
                    hits+=j;
                }
                return hits;
            }
            function plain_escape(n,x,y) {
                // Force region compilation without a call in the loop.
                local tag=typeof n;
                local hits=0.0;
                for(local i=0;i<n;i++) {
                    local z=x, j=0;
                    while(j<8 && z*z<=4.0) { z=z*z+y; ++j; }
                    hits+=j;
                }
                return hits;
            }
            function float_limit(n,x,y) {
                for(local remaining=n*0.5;remaining>0.0;remaining-=0.5) x=blend(x,y);
                return x;
            }
            function late(a,n) { local x=0.125; for(local i=0;i<n;i++) x=blend(x,a[i]); return x }
            for(local j=0;j<3;j++) if(late([1.0,2.0,3.0,4.0],4)!=7.83642578125) throw "late warmup";
            local caught=false; try { late([1.0,2.0,"bad",4.0],4) } catch(e) {caught=true}
            if(!caught) throw "late guard failure lost";
        )SQ"), "define floating loops, calls and late guard");
        size_t sample=0;
        const SQFloat values[] = {0.0, -0.0, 0.125, -3.75, 1.0e150,
            std::numeric_limits<SQFloat>::denorm_min(), std::numeric_limits<SQFloat>::infinity(),
            std::numeric_limits<SQFloat>::quiet_NaN()};
        for(const char *name : {"chain","region","swap","rotate","original","branches","pressure","helpers",
            "nested","continuing","breaking","early","sequential","float_limit","escape_count","plain_escape","cascade"})
            for(SQInteger n : {31,0,1,2,7,127}) for(SQFloat x : values) {
                SQFloat actual = 0;
                CHECK(call(v, name, n, x, -0.25, actual), "floating workload returns a double");
                if(!enabled) reference.push_back(actual);
                else CHECK((std::isnan(actual) && std::isnan(reference[sample])) ||
                    !memcmp(&actual, &reference[sample], sizeof(actual)),
                    "native floating values match interpreter including signed zero and exceptional values");
                ++sample;
            }
#if SQJIT_HAS_X64_NATIVE
        if(enabled) {
            numeric_predicates(v);
            numeric_negation(v);
            register_math_calls(v);
            conditional_exit_slots(v);
            borrowed_exit_slots(v);
            cached_float_exit(v);
            literal_comparison_header(v);
            joined_comparison_bound(v);
            returning_sibling(v);
            literal_at_region_exit(v);
            three_way_predicates(v);
            comparison_replay(v);
            comparison_after_store(v);
            inlined_comparison_owner(v);
            for(const char *name : {"chain","swap","rotate","original","branches","pressure","helpers","nested",
                "continuing","breaking","early","sequential","float_limit","cascade"})
                CHECK(observe(v, name).frame.successes > 0, "floating cases execute native whole functions");
            CHECK(observe(v, "escape_count").loop.successes > 0, "compound floating predicate executes at a native backedge");
            CHECK(observe(v, "plain_escape").loop.successes > 0, "call-free floating region executes natively");
            CHECK(observe(v, "region").loop.successes > 0, "floating loop region executes natively");
            CHECK(observe(v, "late").frame.successes > 0 && observe(v, "late").direct.guard_failures > 0,
                "floating guard test exercises native success and rollback");
        }
#endif
        // Rebinding invalidates the hoisted identity guard without exposing
        // stale register contents or changing argument/return semantics.
        CHECK(run(v, "blend=function(x,y){return x-y;}; if(chain(3,1.0,0.25)!=-1.25) throw \"rebound leaf\";"),
            "floating call guard sees replacement");
        sq_close(v);
    }
    return failures ? 1 : 0;
}
