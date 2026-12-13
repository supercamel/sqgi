/*  see copyright notice in squirrel.h */
#include "sqpcheader.h"
#include "sqfuncproto.h"
#include "sqstring.h"
#include "sqvm.h"
#include "sqarray.h"
#include "sqtable.h"
#include "sqclass.h"
#include "sqclosure.h"
#include "sqjit.h"
#include "sqjit_call_window.h"
#include "sqjit_context.h"
#include "sqjit_compile_timer.h"
#include "sqjit_backend.h"
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "sqjit_platform.h"
#include "sqjit_code.h"
#include "sqjit_intrinsics.h"
#include "sqjit_write_log.h"
#include "sqbytecode.h"
#include "sqmembercache.h"
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <deque>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <memory>
#if SQJIT_HAS_X64_NATIVE
#include <xmmintrin.h>
#else
#include "sqjit_backend_aarch64_emit.h"
#endif

extern SQFUNCTION sq_native_base_assert();
extern int sq_stdmath_extra_kind(SQFUNCTION);
extern bool sq_nativeclosure_is_default_len(SQNativeClosure *);
extern bool sq_stdmath_leaf_matches(SQLEAFFUNCTION, SQUserPointer, const SQNativeMathSpec *);

namespace
{
static_assert(sizeof(SQObject) == 16, "SQObject must be 16 bytes");
static_assert(sizeof(SQObjectPtr) == 16, "SQObjectPtr must be 16 bytes");
static_assert(offsetof(SQObject, _type) == 0 && offsetof(SQObject, _unVal) == 8, "SQObject layout");
static_assert(sizeof(SQUnsignedInteger) == 8 && sizeof(SQInteger) == 8 && sizeof(SQFloat) == 8, "64-bit scalars");

// Record a bounded path through ordinary method and free-function calls. There
// is no speculative execution of script code. All writes, including constructor
// writes, go to a shadow heap until the last guard succeeds. A miss restarts at
// the call with zero heap or stack side effects.
constexpr int MaxSlots = 1024, MaxOps = 50000, MaxDepth = 32;
// Limit both the graph and quadratic alias checks independently of the
// bytecode budget. Very large loops belong in a loop compiler.
constexpr int MaxObjects = 4096, MaxInputs = 4096, MaxStores = 2048, MaxAliases = 8192;

struct Value {
    SQObject sample;
    // The raw sample is used only while recording. At entry, references
    // come from guarded bindings and dynamic numbers (float or int) from cells.
    // An original slot can be forwarded without guessing its current owner.
    int object = -1, cell = -1, original = -1;
    bool literalKey = false;
    Value() : sample(SQObjectPtr()) {}
    Value(const SQObject &s) : sample(s) {}
    bool numeric() const { return sq_isnumeric(sample); }
    double number() const { return sq_type(sample) == OT_FLOAT ? _float(sample) : (double)_integer(sample); }
};
Value integer(SQInteger x)
{
    return SQObjectPtr(x);
}
Value floating(double x)
{
    return SQObjectPtr(SQFloat(x));
}
Value boolean(bool x)
{
    return SQObjectPtr(x);
}

uint64_t bits(double x)
{
    uint64_t b;
    memcpy(&b, &x, sizeof(b));
    return b;
}
double fromBits(uint64_t b)
{
    double x;
    memcpy(&x, &b, sizeof(x));
    return x;
}
double finiteNumber(double x)
{
    return std::isfinite(x);
}
double nanNumber(double x)
{
    return std::isnan(x);
}
double negate(double x)
{
    return -x;
}
double minimum(double x, double y)
{
    return std::isnan(x) || !(std::isnan(y) || y < x) ? x : y;
}
double maximum(double x, double y)
{
    return std::isnan(x) || !(std::isnan(y) || y > x) ? x : y;
}
double clampNumber(double x, double lo, double hi)
{
    if(std::isnan(x) || std::isnan(lo) || std::isnan(hi)) return x + lo + hi;
    return x < lo ? lo : (x > hi ? hi : x);
}
double interpolate(double a, double b, double t)
{
    return a + (b - a) * t;
}

// SQVM::ObjCmp tests raw equality first for two floats. Mixed comparisons
// use numeric equality. Keep those rules even for signed zero and NaN.
enum { Equal = 6, Identical = 7, Mixed = 8 };
template <int kind> int predicate(double a, double b)
{
    const int op = kind & 7;
    if(op == Equal) return a == b;
    const bool eq = (kind & Mixed) ? a == b : bits(a) == bits(b);
    if(op == Identical) return eq;
    const int cmp = eq ? 0 : a < b ? -1 : 1;
    return op == CMP_L    ? cmp < 0
           : op == CMP_LE ? cmp <= 0
           : op == CMP_G  ? cmp > 0
           : op == CMP_GE ? cmp >= 0
                          : cmp;
}
using Compare = int (*)(double, double);
Compare comparison(int kind)
{
    static Compare const tests[] = {predicate<0>,  nullptr,       predicate<2>,  predicate<3>,
                                    predicate<4>,  predicate<5>,  predicate<6>,  predicate<7>,
                                    predicate<8>,  nullptr,       predicate<10>, predicate<11>,
                                    predicate<12>, predicate<13>, predicate<14>, nullptr};
    return kind >= 0 && kind < 16 ? tests[kind] : nullptr;
}

struct Object {
    SQObject sample;
    SQClass *cls;
    SQFunctionProto *proto = nullptr;
    bool fresh;
    std::map<int, Value> fields;
    std::set<int> written;
    std::set<int> scalarRead;
    std::map<SQString *, Value> entries;
    std::vector<SQString *> order;
    int capacity = 0;
    Object(SQObject s, SQClass *k, bool f, SQFunctionProto *pr = nullptr)
        : sample(s), cls(k), proto(pr), fresh(f)
    {
    }
};

struct Input {
    enum Source {
        Stack,
        Field,
        Element,
        DynElement,
        Table,
        OuterObj,
        OuterVal,
        Outer,
        Root,
        Global,
        Delegate,
        Absent,
        Length
    };
    Source source;
    int base, index;
    Value value;
    SQObjectPtr key;
    SQInteger hint = -1;
    SQClosure *closure = nullptr;
    bool alias = false;
    Input(Source s, int b, int i, Value v, const SQObject &k = SQObjectPtr())
        : source(s), base(b), index(i), value(v), key(k)
    {
    }
};
struct Store {
    int base, index;
    Value value;
    bool isOuter;
};
struct Binding {
    SQNativeClosure *callee;
    SQFUNCTION function;
    decltype(SQNativeClosure::_leaf) leaf;
    void *context;
    SQInteger count;
    std::vector<SQInteger> masks;
    bool valid() const
    {
        if(callee->_function != function || callee->_leaf != leaf || callee->_leaf_context != context ||
           callee->_env || callee->_noutervalues || callee->_nparamscheck != count ||
           callee->_typecheck.size() != masks.size())
            return false;
        for(size_t i = 0; i < masks.size(); i++)
            if(callee->_typecheck[i] != masks[i]) return false;
        return true;
    }
};

// A single-owner, fully initialized scalar record can be replaced in
// place. The old identity must not reach any other output of the path.
struct Reuse {
    int parent, index, target;
    SQClass *cls;
};
struct PlainStore {
    int base, index, cell;
    SQObject value;
    bool isOuter;
    bool provenScalar;
};

struct Trace;
struct ExecCtx {
    Trace *trace;
    SQVM *vm;
    SQObjectPtr *stack;
    int missCode;
};

static int traceCppInput(ExecCtx *ctx, int inputIndex);

struct Trace {
    SQJitCode body, checkFields, writeFields;
    int invokeBody(ExecCtx &ctx)
    {
        return reinterpret_cast<int (*)(uint64_t *, SQObject *, SQObjectPtr *, ExecCtx *)>(body.Entry())(
            cells.data(), refs.data(), ctx.stack, &ctx);
    }
    int invokeFields(SQJitCode &code)
    {
        return reinterpret_cast<int (*)(uint64_t *)>(code.Entry())(cells.data());
    }
    SQClosure *entry = nullptr;
    SQUnsignedInteger epoch = 0, memberEpoch = 0;
    struct Cache {
        SQMemberCache *site;
        SQClass *cls;
        int kind, index;
    };
    std::vector<Cache> caches;
    int limit = 0, extent = 0, slots = 0, operations = 0, nativeDepth = 0;
    bool usesFP = false;
    bool writesOuter = false;
    bool fastScalar = false;
    bool allPlainProvenScalar = false;
    bool allowTableReceiver = false;
    std::vector<uint64_t> cells;
    std::vector<Input> inputs;
    std::vector<std::pair<SQClosure *, SQWeakRef *>> roots;
    std::vector<Binding> bindings;
    std::vector<SQObjectPtr> witnesses;
    std::vector<SQClosure *> closures;
    std::vector<SQClass *> shapes;
    std::vector<SQFunctionProto *> protos;
    std::vector<SQObject> refs;
    std::vector<Store> scratch;
    std::vector<int> create;
    std::map<int, int> tableSizes;
    std::vector<SQObjectPtr> keys;
    std::vector<int> mutated;
    std::vector<std::pair<int, int>> distinct;
    std::vector<Store> stores, retained;
    std::vector<int> allocate;
    std::vector<Reuse> recycle;
    std::vector<PlainStore> plain;
    bool reusable();
    std::vector<SQObjectPtr> pins;
    std::vector<const SQObjectPtr *> drops;
    Value temp, result;
    bool modifiesTemp = false;
    int execute(SQVM *vm, SQObjectPtr *stack, SQObjectPtr *out, SQInteger live);
    SQObject resolve(const Value &v, SQObjectPtr *stack) const
    {
        if(v.cell >= 0) {
            if(sq_type(v.sample) == OT_INTEGER) return integer((SQInteger)cells[v.cell]).sample;
            return floating(fromBits(cells[v.cell])).sample;
        }
        if(v.object >= 0) return refs[v.object];
        if(v.original >= 0) return stack[v.original];
        return v.sample;
    }
};

static int traceCppInput(ExecCtx *ctx, int inputIndex)
{
    Trace &t = *ctx->trace;
    SQVM *vm = ctx->vm;
    auto *ss = vm->_sharedstate;
    auto &in = t.inputs[inputIndex];
    const SQObject *x = nullptr;
    switch(in.source) {
    case Input::Table: x = _table(t.refs[in.base])->GetRawSlotHint(in.key, in.hint); break;
    case Input::Outer: {
        auto &o = in.closure->_outervalues[in.index];
        // A read-only capture may close between calls. If we also write a
        // captured cell, re-record to check for aliasing with the new cell.
        if(sq_type(o) != OT_OUTER || !_outer(o)->_valptr ||
           (t.writesOuter && _outer(o)->_valptr == &_outer(o)->_value)) {
            ctx->missCode = 8;
            return 0;
        }
        x = _outer(o)->_valptr;
        break;
    }
    case Input::Global:
    case Input::Root: {
        auto *root = in.closure->_root;
        if(!root || sq_type(root->_obj) != OT_TABLE) {
            ctx->missCode = 9;
            return 0;
        }
        x = in.source == Input::Root ? &root->_obj : _table(root->_obj)->GetRawSlotHint(in.key, in.hint);
        break;
    }
    case Input::Delegate:
        x = _table(in.index ? ss->_array_default_delegate : ss->_number_default_delegate)
                ->GetRawSlotHint(in.key, in.hint);
        break;
    case Input::Absent:
        if(_table(ss->_instance_default_delegate)->GetRawSlot(in.key)) {
            ctx->missCode = 10;
            return 0;
        }
        return 1;
    default: ctx->missCode = 11; return 0;
    }
    const auto &v = in.value;
    if(!x || sq_type(*x) != sq_type(v.sample)) {
        ctx->missCode = 11;
        return 0;
    }
    if(v.cell >= 0) {
        t.cells[v.cell] = (uint64_t)_rawval(*x);
    } else if(v.object >= 0) {
        auto &r = t.refs[v.object];
        if(in.alias && _rawval(r) != _rawval(*x)) {
            ctx->missCode = 12;
            return 0;
        }
        if(t.shapes[v.object] && _instance(*x)->_class != t.shapes[v.object]) {
            ctx->missCode = 13;
            return 0;
        }
        if(t.protos[v.object] && (_closure(*x)->_function != t.protos[v.object] || _closure(*x)->_env)) {
            ctx->missCode = 13;
            return 0;
        }
        r = *x;
    } else if(_rawval(*x) != _rawval(v.sample)) {
        ctx->missCode = 14;
        return 0;
    }
    return 1;
}

#include "sqjit_trace_ir.inc"
#if SQJIT_HAS_X64_NATIVE
#include "sqjit_backend_x64_trace_emit.inc"
#else
#include "sqjit_backend_aarch64_trace_emit.inc"
#endif
#include "sqjit_trace_record.inc"

bool Trace::reusable()
{
    for(const auto &r : recycle) {
        auto &old = _instance(refs[r.parent])->_values[r.index];
        if(sq_type(old) != OT_INSTANCE) return false;
        auto *obj = _instance(old);
        if(obj->_class != r.cls || obj->_uiRef != 1 || obj->_weakref || obj->_hook || obj->_userpointer)
            return false;
        refs[r.target] = old;
    }
    if(allPlainProvenScalar) return true;
    if(checkFields) return invokeFields(checkFields) != 0;
    for(auto &s : plain) {
        if(s.provenScalar) continue;
        const SQObject &old = s.isOuter ? _outer(refs[s.base])->_value : _instance(refs[s.base])->_values[s.index];
        if(ISREFCOUNTED(sq_type(old))) return false;
    }
    return true;
}

int Trace::execute(SQVM *vm, SQObjectPtr *stack, SQObjectPtr *out, SQInteger live)
{
    auto *ss = vm->_sharedstate;
    if(ss->_jit_class_epoch != epoch || vm->_nnativecalls + nativeDepth > MAX_NATIVE_CALLS) return 2;
    for(auto &w : witnesses)
        if(sq_type(_weakref(w)->_obj) == OT_NULL) return 3;
    for(auto *cl : closures)
        if(cl->_env) return 4;
    for(auto &b : bindings)
        if(!b.valid()) return 5;
    for(auto &root : roots)
        if(root.first->_root != root.second) return 9;
    bool cold = false;
    if(memberEpoch != ss->_jit_member_epoch) {
        // Revalidate once per ownership change. Let the interpreter handle
        // any eviction, as that could be the last reference to an old class.
        for(const auto &cache : caches) {
            auto &owner = cache.site->_owner;
            if(sq_type(owner) == OT_NULL)
                cold |= cache.cls != nullptr;
            else if(sq_type(owner) != OT_CLASS || _class(owner) != cache.cls)
                return 21;
        }
        if(!cold) memberEpoch = ss->_jit_member_epoch;
    }

    ExecCtx execCtx{this, vm, stack, 16};
    if(!invokeBody(execCtx)) return execCtx.missCode;

    // Fast path for pure scalar-mutation traces (no allocations, no retained
    // writes, and no refcounted drops that could reach zero).
    if(fastScalar && !cold && scratch.size() <= 8) {
        bool clean = true;
        for(int n = (int)live; n <= extent; ++n) {
            if(sq_type(stack[n]) != OT_NULL) {
                clean = false;
                break;
            }
        }
        SQRefCounted *dropObjs[9];
        size_t nDrops = 0;
        SQObject newTemp{};
        bool tempWrite = false;
        if(clean && modifiesTemp) {
            newTemp = resolve(temp, stack);
            if(sq_type(vm->temp_reg) != sq_type(newTemp) || _rawval(vm->temp_reg) != _rawval(newTemp)) {
                tempWrite = true;
                if(ISREFCOUNTED(sq_type(vm->temp_reg))) dropObjs[nDrops++] = _refcounted(vm->temp_reg);
            }
        }
        SQObject scratchVals[8];
        if(clean && !scratch.empty()) {
            for(size_t i = 0; i < scratch.size(); ++i) {
                const auto &s = scratch[i];
                if(s.index >= live) continue;
                if(ISREFCOUNTED(sq_type(stack[s.index]))) dropObjs[nDrops++] = _refcounted(stack[s.index]);
                scratchVals[i] = resolve(s.value, stack);
            }
        }
        if(clean && nDrops > 0) {
            for(size_t i = 0; i < nDrops; ++i) {
                SQRefCounted *obj = dropObjs[i];
                if(obj->_uiRef > nDrops) continue;
                SQUnsignedInteger cnt = 0;
                for(size_t j = 0; j < nDrops; ++j)
                    if(dropObjs[j] == obj) ++cnt;
                if(obj->_uiRef <= cnt) {
                    clean = false;
                    break;
                }
            }
        }
        if(clean && !allPlainProvenScalar) {
            if(checkFields) {
                if(!invokeFields(checkFields)) clean = false;
            } else {
                for(const auto &s : plain) {
                    if(s.provenScalar) continue;
                    const SQObject &old =
                        s.isOuter ? _outer(refs[s.base])->_value : _instance(refs[s.base])->_values[s.index];
                    if(ISREFCOUNTED(sq_type(old))) {
                        clean = false;
                        break;
                    }
                }
            }
        }
        if(clean) {
            const SQObject res = resolve(result, stack);
            if(writeFields) {
                invokeFields(writeFields);
            } else {
                for(const auto &s : plain) {
                    SQObject &dest =
                        s.isOuter ? _outer(refs[s.base])->_value : _instance(refs[s.base])->_values[s.index];
                    dest._type = sq_type(s.value);
                    dest._unVal.nInteger = s.cell >= 0 ? (SQInteger)cells[s.cell] : (SQInteger)_rawval(s.value);
                }
            }
            if(tempWrite) vm->temp_reg = newTemp;
            for(size_t i = 0; i < scratch.size(); ++i) {
                int idx = scratch[i].index;
                if(idx < live) stack[idx] = scratchVals[i];
            }
            *out = res;
            return 0;
        }
    }

    // The VM leaves the part of the callee window below the caller's top
    // visible. Check every lost owner together, including aliases in temp_reg.
    drops.clear();
    auto drop = [&](const SQObjectPtr &o) {
        if(ISREFCOUNTED(sq_type(o))) drops.push_back(&o);
    };
    bool compact = reusable();
    if(compact)
        for(int n : allocate) refs[n]._type = OT_NULL;
    // A late rejection can leave a prefix of provisional record bindings.
    // Freshly allocated objects have no previous fields to release.
    if(!compact)
        for(int n : create) refs[n]._type = OT_NULL;
    auto &writes = compact ? retained : stores;
    auto &fresh = compact ? allocate : create;
    for(const auto &s : writes) {
        if(sq_type(refs[s.base]) != OT_NULL) {
            if(s.isOuter)
                drop(_outer(refs[s.base])->_value);
            else
                drop(_instance(refs[s.base])->_values[s.index]);
        }
    }
    for(const auto &s : scratch)
        if(s.index < live) drop(stack[s.index]);
    int clearTo = (int)live - 1;
    for(int n = live; n <= extent; ++n)
        if(sq_type(stack[n]) != OT_NULL) {
            clearTo = n;
            drop(stack[n]);
        }
    if(modifiesTemp) drop(vm->temp_reg);
    auto &ctx = sqjit_context(ss);
    // Account for children released with a plain record. Only inspect
    // direct, bounded tables whose entries cannot release another table.
    size_t direct = drops.size();
    for(size_t i = 0; i < direct; ++i) {
        if(sq_type(*drops[i]) != OT_TABLE) continue;
        auto *table = _table(*drops[i]);
        size_t count = 0;
        for(size_t k = 0; k < direct; ++k)
            if(_refcounted(*drops[k]) == table) {
                if(k < i) {
                    count = 0;
                    break;
                }
                ++count;
            }
        if(count < table->_uiRef) continue;
        if(table->_weakref || table->_delegate || table->_jit_epoch_guard || table->Capacity() > 64 ||
           drops.size() + 2 * table->CountUsed() > drops.capacity())
            return 18;
        for(int m = 0; m < table->Capacity(); ++m) {
            const SQObjectPtr *key, *val;
            if(!table->RawSlotAt(m, &key, &val)) continue;
            if(sq_type(*key) != OT_STRING || sq_type(*val) == OT_TABLE) return 19;
            drop(*key);
            drop(*val);
        }
    }
    for(auto *old : drops) {
        if(sq_type(*old) == OT_TABLE) continue;
        auto *owner = _refcounted(*old);
        if(owner->_uiRef > drops.size()) continue;
        SQUnsignedInteger count = 0;
        for(auto *o : drops)
            if(_refcounted(*o) == owner) ++count;
        if(owner->_uiRef > count) continue;
        if(sq_type(*old) == OT_INSTANCE) {
            auto *inst = _instance(*old);
            // A final drop of a written receiver might also release its
            // new children. Defer that case to the ordinary VM.
            for(int n : mutated)
                if(sq_type(refs[n]) == OT_INSTANCE && _instance(refs[n]) == inst) return 22;
            auto *cls = inst->_class;
            if(!inst->_weakref && !inst->_hook && !cls->_udsize) {
                bool scalar = true;
                for(SQUnsignedInteger n = 0; n < cls->_defaultvalues.size(); ++n)
                    if(ISREFCOUNTED(sq_type(inst->_values[n]))) {
                        scalar = false;
                        break;
                    }
                if(scalar) {
                    if(cls->_uiRef <= drops.size()) {
                        SQUnsignedInteger lost = 0;
                        for(auto *o : drops)
                            if(_refcounted(*o) == cls ||
                               (sq_type(*o) == OT_INSTANCE && _instance(*o)->_class == cls))
                                ++lost;
                        if(cls->_uiRef <= lost) return 20;
                    }
                    continue;
                }
            }
        }
        if(!SQJitWriteLog::CanReleaseInContext(ctx, *old, count)) return 17;
    }

    // All guards have passed. Retain sources before replacing any destination.
    if(cold) {
        for(const auto &cache : caches)
            if(cache.cls && sq_type(cache.site->_owner) == OT_NULL) {
                cache.site->SetOwner(cache.cls);
                cache.site->_kind = cache.kind;
                cache.site->_index = cache.index;
            }
        memberEpoch = ss->_jit_member_epoch;
    }
    size_t pin = 0;
    for(int n : fresh) {
        if(shapes[n])
            pins[pin] = shapes[n]->CreateInstance();
        else
            pins[pin] = SQTable::Create(ss, tableSizes.at(n));
        refs[n] = pins[pin++];
    }
    for(int n : mutated) pins[pin++] = refs[n];
    for(auto &s : writes) pins[pin++] = resolve(s.value, stack);
    for(auto &s : scratch)
        if(s.index < live) pins[pin++] = resolve(s.value, stack);
    if(compact && writeFields)
        invokeFields(writeFields);
    else if(compact) {
        for(const auto &s : plain) {
            SQObject &dest =
                s.isOuter ? _outer(refs[s.base])->_value : _instance(refs[s.base])->_values[s.index];
            dest._type = sq_type(s.value);
            dest._unVal.nInteger = s.cell >= 0 ? (SQInteger)cells[s.cell] : (SQInteger)_rawval(s.value);
        }
    }
    *out = resolve(result, stack);
    if(modifiesTemp) vm->temp_reg = resolve(temp, stack);
    size_t next = fresh.size() + mutated.size();
    for(auto &s : writes) {
        if(s.isOuter)
            _outer(refs[s.base])->_value = pins[next++];
        else if(s.index < 0)
            _table(refs[s.base])->NewSlot(keys[-s.index - 1], pins[next++]);
        else
            _instance(refs[s.base])->_values[s.index] = pins[next++];
    }
    for(auto &s : scratch)
        if(s.index < live) stack[s.index] = pins[next++];
    for(int n = live; n <= clearTo; ++n) stack[n].Null();
    while(pin) pins[--pin].Null();
    return 0;
}

// A speculative libm call or conversion must not leak errno or FP status
// on a guard failure. Never speculate with enabled traps or custom rounding.
struct FPState {
#if SQJIT_HAS_X64_NATIVE
    unsigned state = _mm_getcsr();
    int saved = errno;
    ~FPState()
    {
        _mm_setcsr(state);
        errno = saved;
    }
    bool normal() const { return (state & ~63u) == 0x1f80; }
#else
    uint64_t control, status;
    int saved = errno;
    FPState()
    {
        __asm__ volatile("mrs %0, fpcr" : "=r"(control) : : "memory");
        __asm__ volatile("mrs %0, fpsr" : "=r"(status) : : "memory");
    }
    ~FPState()
    {
        __asm__ volatile("msr fpsr, %0" : : "r"(status) : "memory");
        errno = saved;
    }
    bool normal() const { return control == 0; }
#endif
};

struct Method {
    SQJitCode entry;
    SQFunctionProto *proto;
    std::vector<std::unique_ptr<Trace>> paths;
    unsigned misses = 0, attempts = 0;
    bool allowTableReceiver = false;
    bool add(SQClosure *cl, SQObjectPtr *stack, SQInteger live)
    {
        FPState fp;
        if(!fp.normal()) return false;
        ++attempts;
        auto t = std::unique_ptr<Trace>(new Trace);
        t->limit = (int)std::min<SQInteger>(MaxSlots, std::max(live, proto->_nparameters));
        if(!Builder(*t, proto->_sharedstate).build(cl, stack)) return false;
        allowTableReceiver |= t->allowTableReceiver;
        paths.push_back(std::move(t));
        return true;
    }
    static SQInteger run(SQObjectPtr *stack, SQObjectPtr *out, SQClosure *cl, Method *self)
    {
        if(!cl || cl->_function != self->proto || cl->_env || !stack || !out) return 0;
        const SQObjectType recv = sq_type(stack[0]);
        if(recv != OT_INSTANCE && !(self->allowTableReceiver && recv == OT_TABLE)) return 0;
        auto &ctx = sqjit_context(self->proto->_sharedstate);
        auto *vm = ctx.active_vm;
        SQJitCallWindow win{};
        if(!vm || !vm->ci || ctx.active_logs || vm->_debughook ||
           !SQJitCallWindow::Locate(vm, stack, win) || win.live < self->proto->_nparameters ||
           stack <= vm->_stack._vals + vm->_stackbase || (vm->_openouters && vm->_openouters->_valptr >= stack))
            return 0;
        int miss = 1;
        FPState fp;
        if(!fp.normal()) return 0;
        for(auto &path : self->paths) {
            if(path->entry != cl || win.live > path->limit || win.capacity <= path->extent + MIN_STACK_OVERHEAD)
                continue;
            miss = path->execute(vm, stack, out, win.live);
            if(!miss) {
                if(&path != &self->paths.front()) std::swap(path, self->paths.front());
                return SQ_JIT_NATIVE_RETURNED;
            }
        }
        ++self->misses;
        if(ctx.trace && (self->misses <= 4 || (self->misses & (self->misses - 1)) == 0))
            scprintf(_SC("[sqjit] trace miss %s/%d reason=%d n=%u\n"), sqjit_diag_proto_name(self->proto),
                     (int)self->proto->_ninstructions, miss, self->misses);
        if(self->attempts < 14 && self->paths.size() < 8 && self->misses % 8 == 0) {
            SQJitCompileTimer timer(ctx, ctx.checked_timing);
            try {
                self->add(cl, stack, win.live);
            } catch(const std::bad_alloc &) {
            }
        }
        return 0;
    }
};
} // namespace

bool sqjit_try_method_trace(SQFunctionProto *p, SQObjectPtr *stack, SQClosure *cl, SQJitNative *native,
                            SQInteger live)
{
    if(sizeof(SQFloat) != 8 || sizeof(SQInteger) != 8 || !p || !cl || cl->_function != p || !stack ||
       p->_nparameters < 1 || p->_nparameters > p->_stacksize || p->_stacksize > MAX_FUNC_STACKSIZE ||
       (sq_type(stack[0]) != OT_INSTANCE && sq_type(stack[0]) != OT_TABLE) || native->_code)
        return false;
    std::unique_ptr<Method> method;
    try {
        method.reset(new Method);
        method->proto = p;
        if(!method->add(cl, stack, live)) return false;
    } catch(const std::bad_alloc &) {
        return false;
    }
#if SQJIT_HAS_X64_NATIVE
    unsigned char stub[] = {SQJIT_ABI_WIN64 ? 0x49 : 0x48,
                            0xb9,
                            0,
                            0,
                            0,
                            0,
                            0,
                            0,
                            0,
                            0,
                            0x48,
                            0xb8,
                            0,
                            0,
                            0,
                            0,
                            0,
                            0,
                            0,
                            0,
                            0xff,
                            0xe0};
    uintptr_t owner = (uintptr_t)method.get(), fn = (uintptr_t)Method::run;
    memcpy(stub + 2, &owner, 8);
    memcpy(stub + 12, &fn, 8);
    if(!method->entry.Install(stub, sizeof(stub))) return false;
#else
    // Append the owner as argument four and tail-call the common dispatcher.
    SQJitA64Buffer stub = {};
    if(!sqjit_a64_emit_mov_imm_x(&stub, 3, (SQInteger)(intptr_t)method.get()) ||
       !sqjit_a64_emit_mov_imm_x(&stub, 16, (SQInteger)(intptr_t)Method::run) ||
       !sqjit_a64_emit_u32(&stub, 0xd61f0200u) || // br x16
       !method->entry.Install(stub.bytes, stub.size)) return false;
#endif
    void *entry = method->entry.Entry();
    native->_code.SetExternal(entry, method.release(), [](void *x) { delete static_cast<Method *>(x); });
    native->_stack_live_slots = p->_nparameters;
    native->_stack_storage_slots = p->_stacksize;
    native->_requires_vm_frame = false;
    native->_method_trace = true;
    native->_native_kind = SQ_JIT_NATIVE_RAW_CODE;
    return true;
}
