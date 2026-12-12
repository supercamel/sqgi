// Native units for closed, dynamically sized graphs. Only the entry stub and
// sort comparator cross the host ABI. Private calls take this in RAX, the
// caller's descending argument window in RDX, and return failure in CF.
// No VM objects are constructed or modified on speculative paths.
#include "sqjit_object_inline.h"
#include "sqjit_scalar_inline.h"
#include "sqjit_intrinsics.h"
#include "sqjit_backend_x64_scalar.h"
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <deque>
#include <string>
#include <xmmintrin.h>

extern bool sq_nativeclosure_is_base_array(SQNativeClosure *);
extern bool sq_nativeclosure_is_default_len(SQNativeClosure *);
extern bool sq_nativeclosure_is_array_append(SQNativeClosure *);
extern bool sq_nativeclosure_is_array_pop(SQNativeClosure *);
extern bool sq_nativeclosure_is_array_sort(SQNativeClosure *);
extern bool sq_nativeclosure_is_array_join(SQNativeClosure *);
extern bool sq_nativeclosure_is_default_tostring(SQNativeClosure *);
extern bool sq_nativeclosure_is_string_find(SQNativeClosure *);
extern bool sq_nativeclosure_is_string_slice(SQNativeClosure *);
extern bool sq_nativeclosure_is_string_tolower(SQNativeClosure *);
extern bool sq_nativeclosure_is_string_toupper(SQNativeClosure *);
extern SQFUNCTION sq_std_string_split_fn();

namespace {
// Both private arena units and scalarized object programs have already
// checked the builtin identity. Avoid a host call and its register spills.
static bool emit_scalar_math(SQJitNativeCodeBuffer &buf, const SQNativeMathSpec &spec)
{
    if(spec.kind == SQ_NATIVE_MATH_SQRT)
        return sqjit_native_emit_u8(&buf,0xf2) && sqjit_native_emit_u8(&buf,0x0f) &&
            sqjit_native_emit_u8(&buf,0x51) && sqjit_native_emit_u8(&buf,0xc0); // sqrtsd xmm0,xmm0
    if(spec.kind == SQ_NATIVE_MATH_FABS) {
        // Clear only the sign bit, preserving zero and NaN payloads.
        for(unsigned char op : {0xf0,0xd0}) // psllq/psrlq xmm0, 1
            if(!sqjit_native_emit_u8(&buf,0x66) || !sqjit_native_emit_u8(&buf,0x0f) ||
               !sqjit_native_emit_u8(&buf,0x73) || !sqjit_native_emit_u8(&buf,op) ||
               !sqjit_native_emit_u8(&buf,1)) return false;
        return true;
    }
    const void *target = spec.nargs == 1 ? (const void *)spec.unary : (const void *)spec.binary;
    return target && sqjit_native_emit_mov_rax_ptr(&buf,target) && sqjit_native_emit_call_rax(&buf);
}

#include "sqjit_arena_runtime.inc"
#include "sqjit_arena_plan.inc"

static_assert(sizeof(SQFloat) == 8 && sizeof(SQInteger) == 8, "arena code uses 64-bit scalars");
static_assert(offsetof(SQJitObjArena, tbls) <= 127, "arena header uses disp8");
#include "sqjit_backend_x64_strings.inc"
static_assert(offsetof(ArenaExecution, storage) == 0, "R13 also addresses arena storage");
using ArenaBody = SQInteger (*)(ArenaExecution *, const SQInteger *);

struct ArenaLiteral {
    ArenaString view;
    SQInteger slot;
    SQObjectPtr owner;
};

#include "sqjit_backend_x64_survivors.inc"

struct ArenaArtifact {
    ArenaSurvivors survivors;
    std::map<std::basic_string<SQChar>, ArenaLiteral> strings;
    SQObjectPtr split_key;
    unsigned text_methods;
    std::deque<std::vector<SQInteger>> table_orders;
    SQObjectPtr array_constructor;
    bool string_length, table_length;
    SQJitCode mapping;
    ArenaBody root;
    SQInteger stride, delegates;
    SQObjectType parameters[8], result;
    bool floating, writes_temp;
    std::vector<SQJitClassBinding> classes;
    std::vector<SQJitScalarBinding> functions;
    std::vector<SQJitNumericBinding> numbers;

    static void release(void *resource) { delete static_cast<ArenaArtifact *>(resource); }
    bool text_matches(SQSharedState *ss, const SQObjectPtr &root) const;

    static SQInteger run(SQObjectPtr *stack, SQObjectPtr *out, SQClosure *closure, ArenaArtifact *a)
    {
        if(!sqjit_class_bindings_match(a->classes, stack, closure) || !closure->_root ||
            sq_type(closure->_root->_obj) != OT_TABLE || _table(closure->_root->_obj) != _table(stack[0]))
            return SQ_JIT_NATIVE_GUARD_FAILED;
        auto *p = closure->_function;
        auto &ctx = sqjit_context(p->_sharedstate);
        auto *vm = ctx.active_vm;
        if(vm && ISREFCOUNTED(sq_type(vm->temp_reg)) &&
            (!a->writes_temp || ctx.active_logs || !SQJitWriteLog::CanReleaseInContext(ctx, vm->temp_reg)))
            return SQ_JIT_NATIVE_GUARD_FAILED;
        if(a->floating && (_mm_getcsr() & 0xffc0) != 0x1f80) return SQ_JIT_NATIVE_GUARD_FAILED;
        if(!arena_delegates_match(p->_sharedstate, a->delegates)) return SQ_JIT_NATIVE_GUARD_FAILED;
        if(a->delegates & 8) {
            const auto &delegate = p->_sharedstate->_array_default_delegate;
            SQObjectPtr target;
            if(sq_type(delegate) != OT_TABLE || !_table(delegate)->GetStr(_SC("pop"), 3, target) ||
               sq_type(target) != OT_NATIVECLOSURE) return SQ_JIT_NATIVE_GUARD_FAILED;
            auto *fn = _nativeclosure(target);
            if(fn->_env || !sq_nativeclosure_is_array_pop(fn) || fn->_nparamscheck != 1 ||
               fn->_typecheck.size() != 1 || fn->_typecheck[0] != _RT_ARRAY)
                return SQ_JIT_NATIVE_GUARD_FAILED;
        }
        if(a->text_methods && !a->text_matches(p->_sharedstate, stack[0])) return SQ_JIT_NATIVE_GUARD_FAILED;
        if(sq_type(a->array_constructor) == OT_STRING) {
            SQObjectPtr target;
            if(!_table(stack[0])->GetRaw(a->array_constructor, target) || sq_type(target) != OT_NATIVECLOSURE ||
                _nativeclosure(target)->_env || !sq_nativeclosure_is_base_array(_nativeclosure(target)))
                return SQ_JIT_NATIVE_GUARD_FAILED;
        }
        auto length_matches = [](const SQObjectPtr &delegate, SQInteger kind) {
            SQObjectPtr target;
            if(sq_type(delegate) != OT_TABLE || !_table(delegate)->GetStr(_SC("len"), 3, target) ||
               sq_type(target) != OT_NATIVECLOSURE) return false;
            auto *fn = _nativeclosure(target);
            return !fn->_env && sq_nativeclosure_is_default_len(fn) && fn->_nparamscheck == 1 &&
                fn->_typecheck.size() == 1 && fn->_typecheck[0] == kind;
        };
        if((a->string_length && !length_matches(p->_sharedstate->_string_default_delegate, _RT_STRING)) ||
           (a->table_length && !length_matches(p->_sharedstate->_table_default_delegate, _RT_TABLE)))
            return SQ_JIT_NATIVE_GUARD_FAILED;
        for(const auto &binding : a->functions) {
            SQObjectPtr value;
            const auto &expected = _weakref(binding.target)->_obj;
            if(sq_type(expected) != OT_CLOSURE || _closure(expected)->_env || !_closure(expected)->_root ||
                sq_type(_closure(expected)->_root->_obj) != OT_TABLE || _table(_closure(expected)->_root->_obj) != _table(stack[0]) ||
                !_table(stack[0])->GetRaw(binding.key, value) || sq_type(value) != OT_CLOSURE ||
                _closure(value) != _closure(expected)) return SQ_JIT_NATIVE_GUARD_FAILED;
        }
        if(!sqjit_x64_numbers_match(a->numbers, stack, closure)) return SQ_JIT_NATIVE_GUARD_FAILED;
        SQInteger args[8];
        ArenaString inputs[8];
        for(SQInteger n = 1; n < p->_nparameters; ++n) {
            if(sq_type(stack[n]) != a->parameters[n]) return SQ_JIT_NATIVE_GUARD_FAILED;
            if(a->parameters[n] == OT_STRING) {
                auto *str = _string(stack[n]);
                inputs[n] = {str->_val, str->_len};
                args[7-n] = (SQInteger)(uintptr_t)&inputs[n];
            } else std::memcpy(&args[7-n], &stack[n]._unVal, sizeof(SQInteger));
        }
        ArenaExecution exec;
        exec.failed = 0;
        arena_init(&exec.storage, a->stride);
        SQInteger result = a->root(&exec, args + 7);
        arena_destroy(&exec.storage);
        if(exec.failed) return SQ_JIT_NATIVE_GUARD_FAILED;

        if(vm && a->writes_temp) vm->temp_reg.Null();
        if(a->result == OT_FLOAT) {
            SQFloat v;
            std::memcpy(&v, &result, sizeof(v));
            *out = v;
        } else if(a->result == OT_BOOL) *out = (result != 0);
        else *out = result;
        return SQ_JIT_NATIVE_RETURNED;
    }
};

// Preserve sqbaselib's heap order, including tie breaks. The comparator is a
// read-only leaf, so the backing store cannot move while this pointer is live.
static SQInteger arena_sort(ArenaExecution *exec, SQInteger index, ArenaBody compare)
{
    auto &a = exec->storage;
    if(index <= 0 || index >= a.arr_len) return 0;
    auto &arr = a.arrs[index];
    auto *data = arr.data;
    auto cmp = [&](SQInteger i, SQInteger j) {
        SQInteger args[3] = {data[j], data[i], 0};
        return compare(exec, args + 2);
    };
    auto sift = [&](SQInteger parent, SQInteger bottom) {
        while(parent * 2 <= bottom) {
            SQInteger child = parent * 2;
            if(child != bottom && cmp(child, child + 1) <= 0) ++child;
            if(exec->failed) return false;
            auto order = cmp(parent, child);
            if(exec->failed) return false;
            if(order >= 0) break;
            if(parent == child) return false;
            std::swap(data[parent], data[child]);
            parent = child;
        }
        return true;
    };
    if(arr.len > 1) {
        for(SQInteger i = arr.len / 2; i >= 0; --i)
            if(!sift(i, arr.len - 1)) return 0;
        for(SQInteger i = arr.len - 1; i >= 1; --i) {
            std::swap(data[0], data[i]);
            if(!sift(0, i - 1)) return 0;
        }
    }
    return index;
}

static SQInteger arena_filled_array(SQJitObjArena *a, SQInteger count, SQInteger value)
{
    if(count < 0 || count > (1 << 20)) return 0;
    auto id = arena_alloc_arr(a);
    if(!id) return 0;
    auto &arr = a->arrs[id];
    if(count > arr.cap) {
        if(!arena_reserve(a, count * sizeof(SQInteger))) return 0;
        auto *data = (SQInteger *)std::malloc(count * sizeof(SQInteger));
        if(!data) return 0;
        arr.cap = count;
        arr.data = data;
    }
    arr.len = count;
    std::fill_n(arr.data, count, value);
    return id;
}

// Allocate the payload and its type tags together so cleanup and the
// arena budget still cover the entire array. The logical length stays n.
static SQInteger arena_filled_numbers(SQJitObjArena *a, SQInteger n, SQInteger value, SQInteger kind)
{
    if(n < 0 || n > (1 << 19)) return 0;
    const auto id = arena_filled_array(a, 2*n, value);
    if(!id) return 0;
    auto &arr = a->arrs[id];
    std::fill_n(arr.data+n, n, kind);
    arr.len = n;
    return id;
}

static SQInteger arena_rewind(SQJitObjArena *a, SQInteger mark, SQInteger result)
{
    while(a->arr_len > mark) {
        auto &arr = a->arrs[--a->arr_len];
        if(arr.data != arr.inline_data) {
            a->available += arr.cap * sizeof(SQInteger);
            std::free(arr.data);
        }
    }
    return result;
}

static void arena_reset_iteration(ArenaExecution *exec, SQInteger mark)
{
    arena_rewind(&exec->storage, mark, 0);
    arena_text_reset(exec);
}

struct ArenaOffset {
    static constexpr bool extended = true;
    SQInteger entry = -1, bridge = -1;
    bool rewind = false;
    bool emitting = false;
};
struct X64Arena : SQJitArenaPlan<ArenaOffset> {
    SQJitNativeCodeBuffer buf;
    std::vector<SQJitNativeReloc> calls, bridges, branches;
    std::vector<SQInteger> failures;
    // Share literal bits across inlined copies. RIP-relative operands stay
    // valid when the completed buffer moves into its executable mapping.
    std::map<SQInteger,SQInteger> doubles;
    std::vector<SQJitNativeReloc> double_refs;
    void float_literal(SQInteger dst, SQInteger raw) {
        if(raw == 0) bytes({0x66,0x0f,0x57,0xc0}); // positive zero only
        else {
            auto id = doubles.emplace(raw,doubles.size()).first->second;
            bytes({0xf2,0x0f,0x10,0x05}); // movsd xmm0,[rip+disp32]
            double_refs.push_back({buf.size,id});
            word(0);
        }
        ok &= sqjit_native_emit_mov_local_float_xmm0(&buf,dst);
    }
    SQInteger scratch;
    bool ok = true;
    bool dense_tables = false;
    SQInteger frame_slots = 0;
    SQInteger rewind_header = -1, compact_header = -1;
    void plan_lifetimes();
    bool saved_pins = false;
    SQInteger array_walk(const ArenaUnit &u) const;
    void callees(const AType &fn, std::vector<SQInteger> &pending) const;
    void compact_objects();
    SQInteger inline_depth = 0;
    SQInteger inline_budget = 384;
    // R10 caches the current receiver address. Drop it at block boundaries
    // unless invariant_body proves the incoming addresses agree.
    SQInteger receiver = -1;
    // R9 and R11 hold length and data for one array field of that receiver.
    SQString *array_key = nullptr;
    SQInteger array_use = -1;
    SQInteger indexed_use(const ArenaUnit &unit, SQInteger ip, SQInteger slot);
    SQInteger invariant_body(const ArenaUnit &unit, SQInteger start) const;
    SQInteger text_checkpoint(const ArenaUnit &unit) const;
    struct FixedArray { SQInteger offset = 0, length = 0; bool indirect = false, tagged = false; };
    std::map<uint32_t, FixedArray> fixed_arrays;
    SQInteger fixed_start = 0;
    SQInteger reusable_array = -1;
    bool find_fixed_arrays(std::vector<SQInteger> &reset);
    const FixedArray *descriptor(const AType &recv, SQInteger ip) const;
    void append(const AType &recv, SQInteger ip, SQInteger slot, SQInteger value, SQInteger literal = 0);
    bool fixed_access(const ArenaUnit &unit, SQInteger ip, SQInteger src, bool writing);
    // Inlined calls share the argument window. Put optional tags in a
    // parallel window beyond all payload slots, scratch and the arena mark.
    static constexpr SQInteger mark_slot = 128 + 4;
    SQInteger kind_slot(SQInteger r) const { return (optional_fields ? mark_slot+1 : scratch+4) + r; }
    SQInteger object_stride() const { return 1 + max_fields * (optional_fields ? 2 : 1); }
    void mixed_binary(const SQInstruction &i, const std::vector<AType> &st);
    void pin_slots(const ArenaUnit &unit);
    void finish(bool failed) {
        bytes({0xc9}); // leave
        if(buf.pinned_slots[0] >= 0)
            ok &= sqjit_native_emit_pop_r13(&buf) && sqjit_native_emit_pop_rbx(&buf) &&
                sqjit_native_emit_pop_r15(&buf) && sqjit_native_emit_pop_r14(&buf);
        bytes({(unsigned char)(failed ? 0xf9 : 0xf8),0xc3}); // failure in carry
    }
    std::unique_ptr<ArenaArtifact> artifact;
    X64Arena() {
        for(auto &slot : buf.pinned_slots) slot = -1;
    }
    void bytes(std::initializer_list<unsigned char> data) {
        for(auto b : data) ok &= sqjit_native_emit_u8(&buf, b);
    }
    void word(SQInteger n) { ok &= sqjit_native_emit_i32(&buf, n); }
    // Adjacent slot transfers often span a PREPCALL and an inlined
    // receiver. A label or any intervening machine code ends forwarding.
    SQInteger rax_slot = -1, rax_end = -1;
    void load(SQInteger src) {
        if(rax_end == buf.size && rax_slot == buf.local_base + src) {
            // A register-only floating copy may have rebound this slot.
            ok &= sqjit_native_flush_float_cache(&buf,src);
            if(rax_end == buf.size) return;
        }
        ok &= sqjit_native_emit_mov_rax_mem(&buf, src);
        rax_slot = buf.local_base + src;
        rax_end = buf.size;
    }
    void store(SQInteger dst) {
        ok &= sqjit_native_emit_mov_mem_rax(&buf, dst);
        rax_slot = buf.local_base + dst;
        rax_end = buf.size;
    }
    void copy(SQInteger dst, SQInteger src) {
        if(dst != src) { load(src); store(dst); }
    }
    void constant(SQInteger dst, SQInteger val) {
        ok &= sqjit_native_emit_mov_mem_integer(&buf, dst, val);
    }
    void imm(SQInteger value) { ok &= sqjit_native_emit_mov_rax_imm64(&buf, value); }
    SQInteger jump(int cc = 0) {
        SQInteger pos = -1;
        if(cc) ok &= sqjit_native_emit_jcc_placeholder(&buf, (SQJitNativeJcc)cc, &pos);
        else ok &= sqjit_native_emit_jmp_placeholder(&buf, &pos);
        return pos;
    }
    void bind(SQInteger pos, SQInteger target) {
        rax_end = -1;
        if(!ok || target < 0 || !sqjit_native_patch_i32(&buf, pos, target - pos - 4)) ok = false;
    }
    void guard(int failure) {
        // Only the success path continues. On failure all private frames are
        // abandoned, so cached values need no stores on either edge here.
        bytes({0x0f, (unsigned char)failure});
        failures.push_back(buf.size);
        word(0);
    }
    void nonzero() {
        ok &= sqjit_native_emit_test_rax_rax(&buf);
        guard(SQ_JIT_JCC_E);
    }
    void helper(const void *fn, bool required = true) {
        // A new host helper must not silently invalidate promoted fields.
        if(register_count) { ok = false; return; }
        receiver = -1;
        ok &= sqjit_native_emit_mov_rdi_r13(&buf) && sqjit_native_emit_mov_rax_ptr(&buf, fn) &&
            sqjit_native_emit_call_rax(&buf);
        if(required) nonzero();
    }
    void call(SQInteger uid, SQInteger base, bool reuse = false, bool float_result = false) {
        auto &target = units[uid];
        auto *p = target.proto;
        if(reuse && !target.emitting && !target.rewind && inline_depth < 4 &&
           p->_ninstructions <= 64 && p->_ninstructions <= inline_budget &&
           buf.local_base + base + p->_stacksize <= 128) {
            // Ordinary calls take the receiver in RAX. An inlined callee
            // reads it from the shared window, so materialize a pinned
            // receiver after switching to the callee's slot numbering.
            inline_budget -= p->_ninstructions;
            const auto saved = scratch;
            const bool pinned_receiver = sqjit_native_pinned_slot_reg(&buf, base) >= 0;
            scratch = p->_stacksize;
            buf.local_base += base;
            frame_slots = std::max(frame_slots, buf.local_base + (optional_fields ? kind_slot(scratch) : scratch + 4));
            ++inline_depth;
            SQInteger outer[3];
            std::copy(buf.pinned_slots, buf.pinned_slots+3, outer);
            for(auto &slot : buf.pinned_slots) slot = -1;
            if(pinned_receiver) store(0);
            pin_slots(target);
            if(!body(target)) ok = false;
            if(target.ret_type.kind == AK_FLOAT && !float_result)
                bytes({0x66,0x48,0x0f,0x7e,0xc0}); // movq rax,xmm0
            buf.integer_registers.clear();
            std::copy(outer, outer+3, buf.pinned_slots);
            --inline_depth;
            buf.local_base -= base;
            scratch = saved;
            return;
        }
        ok &= sqjit_native_flush_float_cache(&buf);
        if(units[uid].proto->_nparameters > 1) ok &= sqjit_native_emit_lea_rdx_mem(&buf, base);
        bytes({0xe8});
        calls.push_back({buf.size, uid});
        word(0);
        guard(SQ_JIT_JCC_B);
        if(float_result) bytes({0x66,0x48,0x0f,0x6e,0xc0}); // movq xmm0,rax
    }
    SQInteger bits(const SQObjectPtr &v) {
        if(sq_type(v) == OT_STRING) {
            auto *s = _string(v);
            auto &literal = artifact->strings[std::basic_string<SQChar>(s->_val, s->_len)];
            if(sq_type(literal.owner) == OT_NULL) literal.slot = artifact->strings.size()-1;
            literal.view = {s->_val, s->_len};
            literal.owner = v;
            return (SQInteger)(uintptr_t)&literal.view;
        }
        SQInteger x = 0;
        if(sq_type(v) != OT_NULL)
            std::memcpy(&x, &v._unVal, sizeof(x));
        return x;
    }
    static bool numeric(AKind k) { return k == AK_INT || k == AK_FLOAT; }
    static bool handle(AKind k) { return k == AK_OBJ || k == AK_ARR || k == AK_TBL; }
    static SQObjectType tag(AKind k) {
        return k == AK_FLOAT ? OT_FLOAT : k == AK_BOOL ? OT_BOOL : is_text(k) ? OT_STRING : OT_INTEGER;
    }
    void bridge(SQInteger uid);
    std::map<SQInteger,std::vector<SQInteger>> initializers;
    void find_initializers();
    unsigned register_count = 0;
    std::map<std::pair<uint32_t,SQString *>, unsigned> register_fields;
    void find_register_fields();
    int field_register(uint32_t mask, SQString *key) const {
        auto it=register_fields.find(std::make_pair(mask,key));
        return it==register_fields.end() ? -1 : (int)it->second;
    }
    void read_field_reg(unsigned reg) {
        bytes({0x41,0x0f,0x28,(unsigned char)(0xc0+reg)}); // movaps xmm0,xmm8+reg
    }
    void write_field_reg(unsigned reg) {
        bytes({0x44,0x0f,0x28,(unsigned char)(0xc0+(reg<<3))}); // movaps xmm8+reg,xmm0
    }
    void allocate(SQInteger kid, SQInteger base = -1);
    bool field(const AType &obj, SQString *key, SQInteger src, SQInteger value, bool floating,
               SQOpcode op = _OP_GET, bool address = false);
    void array(SQInteger slot);
    void literal_table(SQOpcode op, SQInteger table, SQInteger key, SQInteger value = -1,
                       SQInteger fixed_key = 0);
    bool table_order(const ArenaUnit &unit, uint32_t mask, std::vector<SQInteger> &order);
    bool text_call(const SQInstruction &i, TextMethod method);
    bool invoke(const ArenaUnit &caller, SQInteger ip);
    bool body(ArenaUnit &unit, const std::vector<SQInteger> *reset_text = nullptr);
    bool dead_test_outputs(const ArenaUnit &u, SQInteger ip, SQInteger test);
    SQInteger null_test(const ArenaUnit &u, SQInteger ip, SQJitX64FloatLoops &loops);
    SQInteger mask_test(const ArenaUnit &u, SQInteger ip, SQJitX64FloatLoops &loops);
    bool emit(ArenaUnit &unit, SQInteger ip, SQJitX64FloatLoops &loops, bool walking);
    bool build(SQFunctionProto *p, SQObjectPtr *entry, SQClosure *closure,
               SQJitNative *native, SQJitCompileAttempt &attempt);
};

bool ArenaArtifact::text_matches(SQSharedState *ss, const SQObjectPtr &root) const
{
    auto matches = [](const SQObjectPtr &obj, SQInteger arity, std::initializer_list<SQInteger> types,
                      bool (*is_builtin)(SQNativeClosure *)) {
        if(sq_type(obj) != OT_NATIVECLOSURE) return false;
        auto *fn = _nativeclosure(obj);
        if(fn->_env || fn->_nparamscheck != arity || fn->_typecheck.size() != types.size() ||
           !is_builtin(fn)) return false;
        unsigned i = 0;
        for(auto type : types) if(fn->_typecheck[i++] != type) return false;
        return true;
    };
    auto string_method = [&](const SQChar *name, SQInteger arity, SQInteger second, bool (*pred)(SQNativeClosure *)) {
        SQObjectPtr obj;
        return sq_type(ss->_string_default_delegate) == OT_TABLE &&
            _table(ss->_string_default_delegate)->GetStr(name, scstrlen(name), obj) &&
            matches(obj, arity, {_RT_STRING, second, _RT_INTEGER | _RT_FLOAT}, pred);
    };
    const SQInteger num = _RT_INTEGER | _RT_FLOAT;
    SQObjectPtr obj;
    if((text_methods & (1u << X64Arena::TEXT_FIND)) &&
       !string_method(_SC("find"), -2, _RT_STRING, sq_nativeclosure_is_string_find)) return false;
    if((text_methods & (1u << X64Arena::TEXT_SLICE)) &&
       !string_method(_SC("slice"), -1, num, sq_nativeclosure_is_string_slice)) return false;
    if((text_methods & (1u << X64Arena::TEXT_LOWER)) &&
       !string_method(_SC("tolower"), -1, num, sq_nativeclosure_is_string_tolower)) return false;
    if((text_methods & (1u << X64Arena::TEXT_UPPER)) &&
       !string_method(_SC("toupper"), -1, num, sq_nativeclosure_is_string_toupper)) return false;
    if((text_methods & (1u << X64Arena::TEXT_INTEGER)) &&
       (sq_type(ss->_number_default_delegate) != OT_TABLE ||
        !_table(ss->_number_default_delegate)->GetStr(_SC("tostring"), 8, obj) ||
        !matches(obj, 1, {-1}, sq_nativeclosure_is_default_tostring))) return false;
    if((text_methods & ((1u << X64Arena::TEXT_JOIN) | (1u << X64Arena::TEXT_ARRAY_JOIN))) &&
       (sq_type(ss->_array_default_delegate) != OT_TABLE ||
        !_table(ss->_array_default_delegate)->GetStr(_SC("join"), 4, obj) ||
        !matches(obj, -1, {_RT_ARRAY, _RT_STRING}, sq_nativeclosure_is_array_join))) return false;
    if((text_methods & (1u << X64Arena::TEXT_SPLIT)) &&
       (sq_type(root) != OT_TABLE || !_table(root)->GetRaw(split_key, obj) ||
        !matches(obj, -3, {-1, _RT_STRING, _RT_STRING, _RT_BOOL},
                 [](SQNativeClosure *fn) { return fn->_function == sq_std_string_split_fn(); }))) return false;
    return true;
}

bool X64Arena::text_call(const SQInstruction &i, TextMethod method)
{
    const auto base = i._arg2;
    const auto count = i._arg3;
    if(method == TEXT_SPLIT) {
        ok &= sqjit_native_emit_mov_rsi_mem(&buf, base+1) && sqjit_native_emit_mov_rdx_mem(&buf, base+2) &&
            (count == 4 ? sqjit_native_emit_mov_rcx_mem(&buf, base+3) : sqjit_native_emit_mov_rcx_imm64(&buf, 0));
        helper((const void *)arena_text_split);
        return ok;
    }
    ok &= sqjit_native_emit_mov_rsi_mem(&buf, base);
    if(method == TEXT_INTEGER) {
        helper((const void *)arena_text_integer);
    } else if(method == TEXT_JOIN || method == TEXT_ARRAY_JOIN) {
        ok &= count == 2 ? sqjit_native_emit_mov_rdx_mem(&buf, base+1) : sqjit_native_emit_mov_rdx_i64(&buf, 0);
        helper(method == TEXT_JOIN ? (const void *)arena_text_join : (const void *)arena_array_join);
    } else {
        ok &= count >= 2 ? sqjit_native_emit_mov_rdx_mem(&buf, base+1) : sqjit_native_emit_mov_rdx_i64(&buf, 0);
        if(count == 3) ok &= sqjit_native_emit_mov_rcx_mem(&buf, base+2);
        else if(method == TEXT_FIND) ok &= sqjit_native_emit_mov_rcx_imm64(&buf, 0);
        else bytes({0x48,0x8b,0x4e,offsetof(ArenaString,length)}); // end defaults to receiver length
        if(method == TEXT_FIND) helper((const void *)arena_text_find, false);
        else if(method == TEXT_SLICE) helper((const void *)arena_text_range<0>);
        else if(method == TEXT_LOWER) helper((const void *)arena_text_range<1>);
        else if(method == TEXT_UPPER) helper((const void *)arena_text_range<-1>);
        else return false;
    }
    return ok;
}

// Host ABI entry for the root or a leaf comparator. R13 holds the arena and
// R12 limits private recursion. Neither register is clobbered by host helpers.
void X64Arena::bridge(SQInteger uid)
{
    units[uid].bridge = buf.size;
    ok &= sqjit_native_emit_push_rbp(&buf) && sqjit_native_emit_push_abi_preserved_arg_regs(&buf) &&
        sqjit_native_emit_push_r12(&buf) && sqjit_native_emit_push_r13(&buf) &&
        sqjit_native_emit_mov_r13_rdi(&buf);
#if !SQJIT_ABI_WIN64
    bytes({0x48,0x89,0xf2}); // mov rdx,rsi
#endif
#if SQJIT_ABI_WIN64
    // XMM8..15 are nonvolatile across the Windows host boundary.
    if(register_count) {
        ok &= sqjit_native_emit_alloc_frame(&buf,16*register_count);
        for(unsigned n=0;n<register_count;++n)
            bytes({0xf3,0x44,0x0f,0x7f,(unsigned char)(0x44+(n<<3)),0x24,(unsigned char)(16*n)});
    }
#endif
    bytes({0x41,0xbc}); word(64); // mov r12d,64
    bytes({0x31,0xc0,0xe8}); // root receiver is a symbolic handle
    calls.push_back({buf.size, uid});
    word(0);
    auto success = jump(SQ_JIT_JCC_AE);
    bytes({0x49,0xc7,0x85}); word(offsetof(ArenaExecution, failed)); word(1);
    bind(success, buf.size);
#if SQJIT_ABI_WIN64
    if(register_count) {
        for(unsigned n=0;n<register_count;++n)
            bytes({0xf3,0x44,0x0f,0x6f,(unsigned char)(0x44+(n<<3)),0x24,(unsigned char)(16*n)});
        bytes({0x48,0x81,0xc4}); word(16*register_count);
    }
#endif
    ok &= sqjit_native_emit_pop_r13(&buf) && sqjit_native_emit_pop_r12(&buf) &&
        sqjit_native_emit_pop_abi_preserved_arg_regs(&buf) && sqjit_native_emit_pop_rbp(&buf) &&
        sqjit_native_emit_ret(&buf);
}

// A class constructed once in a straight-line root prefix has one private
// identity throughout this invocation. Use XMM8..15 for its non-null doubles
// when all field accesses resolve to one class and no host call can intervene.
// Aliases and calls into other private units use the same register assignment.
void X64Arena::find_register_fields()
{
    if(classes.empty() || !uses_float || !arr_elem_types.empty() || !tbl_val_types.empty() ||
       text_storage || text_methods || string_length) return;
    for(const auto &n : num_bindings)
        if(n.kind > 0 && n.kind != SQ_NATIVE_MATH_SQRT && n.kind != SQ_NATIVE_MATH_FABS) return;
    uint32_t single=0, excluded=0;
    for(const auto &u : units) {
        bool prefix = u.kind == U_ROOT;
        for(SQInteger ip=0; ip<u.proto->_ninstructions; ++ip) {
            const auto &st=u.state[ip];
            if(st.empty()) continue;
            const auto &i=u.proto->_instructions[ip];
            if(u.kind == U_ROOT && u.analysis.facts[ip].target == 0) return;
            if(ip && u.analysis.leaders[ip]) prefix=false;
            if((i.op == _OP_CALL || i.op == _OP_TAILCALL) && st[i._arg1].kind == AK_PREP_CTOR) {
                const auto bit=1u << st[i._arg1].ref_id;
                if(!prefix || (single & bit)) return;
                single |= bit;
            }
            if((i.op == _OP_EQ || i.op == _OP_NE) && is_text(st[i._arg2].kind)) return;
            if(i.op != _OP_GETK && i.op != _OP_GET && i.op != _OP_SET && i.op != _OP_COMPARITH) continue;
            const auto &obj=st[i.op == _OP_GETK ? i._arg2 :
                i.op == _OP_COMPARITH ? (uint32_t)i._arg1 >> 16 : i._arg1];
            if(obj.kind == AK_OBJ && (obj.mask & (obj.mask-1))) excluded |= obj.mask;
        }
    }
    for(size_t k=0;k<classes.size();++k) {
        if(!(single & ~excluded & (1u << k))) continue;
        const auto &c=classes[k];
        for(size_t f=0; f<c.field_types.size() && register_count<8; ++f) {
            if(c.field_types[f].kind == AK_FLOAT && !c.field_types[f].nullable)
                register_fields[std::make_pair(1u << k,_string(c.binding.fields[f]))]=register_count++;
        }
    }
}

// A constructor consisting only of direct parameter stores has no
// observable intermediate state. Initialize each field exactly once from
// the caller's arguments or its declared default, without a private call.
void X64Arena::find_initializers()
{
    for(size_t k=0; k<classes.size(); ++k) {
        const auto &ci=classes[k];
        if(ci.ctor_unit<0) continue;
        const auto &u=units[ci.ctor_unit];
        auto *p=u.proto;
        std::vector<SQInteger> fields(ci.field_types.size(),-1);
        for(SQInteger ip=0; ip<p->_ninstructions; ++ip) {
            if(u.state[ip].empty()) break;
            const auto &i=p->_instructions[ip];
            if(i.op==_OP_RETURN) {
                if(i._arg0==255) initializers.emplace(k,std::move(fields));
                break;
            }
            if(i.op==_OP_LINE) continue;
            if(i.op==_OP_LOAD || i.op==_OP_DLOAD) {
                if(i._arg0<p->_nparameters || (i.op==_OP_DLOAD && i._arg2<p->_nparameters)) break;
                continue;
            }
            if(i.op!=_OP_SET || i._arg0!=255 || i._arg1!=0 || i._arg3==0 || i._arg3>=p->_nparameters) break;
            auto key=u.state[ip][i._arg2].str_lit;
            auto it=ci.field_map.find(key);
            if(!key || it==ci.field_map.end() || optional_number(ci.field_types[it->second])) break;
            fields[it->second]=i._arg3;
        }
    }
}

// The handle is a byte offset, never an interior pointer. Growth may move
// obj_mem, so the slow path invalidates the cached base. Offset zero is null.
void X64Arena::allocate(SQInteger kid, SQInteger base)
{
    bytes({0x49,0x8b,0x45,offsetof(SQJitObjArena,obj_len)});
    bytes({0x49,0x3b,0x45,offsetof(SQJitObjArena,obj_cap)});
    if(register_count) guard(SQ_JIT_JCC_AE);
    else {
        SQJitX64FloatSnapshot snapshot(buf);
        bytes({0x0f,SQ_JIT_JCC_B}); // skip the spills as well as the call
        const auto room = buf.size;
        word(0);
        helper((const void *)arena_grow_obj);
        ok &= snapshot.Restore(buf,true);
        bytes({0x49,0x8b,0x45,offsetof(SQJitObjArena,obj_len)});
        bind(room, buf.size);
    }
    bytes({0x49,0xff,0x45,offsetof(SQJitObjArena,obj_len)});
    ok &= sqjit_native_emit_imul_rax_i32(&buf, object_stride()*8);
    bytes({0x49,0x8b,0x4d,offsetof(SQJitObjArena,obj_mem),0x48,0x01,0xc1}); // rcx = base + handle
    // A private record uses the class word as a field presence bitmap.
    bytes({0x48,0xc7,0x01}); word(kid < 0 ? 0 : kid);
    if(kid < 0) return;
    const auto &defaults = classes[kid].binding.defaults;
    const auto *fields = base < 0 ? nullptr : &initializers.at(kid);
    for(size_t f = 0; f < defaults.size(); ++f) {
        auto reg = field_register(1u << kid,_string(classes[kid].binding.fields[f]));
        if(reg >= 0) {
            if(fields && (*fields)[f] >= 0) {
                ok &= sqjit_native_emit_mov_xmm0_local_float(&buf,base + (*fields)[f]);
                write_field_reg(reg);
            } else {
                ok &= sqjit_native_emit_mov_rdx_i64(&buf,bits(defaults[f]));
                bytes({0x66,0x4c,0x0f,0x6e,(unsigned char)(0xc2+(reg<<3))}); // movq xmm8+reg,rdx
            }
            continue;
        }
        if(fields && (*fields)[f] >= 0) {
            const auto slot = base + (*fields)[f];
            if(classes[kid].field_types[f].kind == AK_FLOAT) {
                ok &= sqjit_native_emit_mov_xmm0_local_float(&buf,slot);
                bytes({0xf2,0x0f,0x11,0x81}); word((f+1)*8);
            } else {
                ok &= sqjit_native_emit_mov_rdx_mem(&buf,slot);
                bytes({0x48,0x89,0x91}); word((f+1)*8);
            }
            continue;
        }
        if(optional_number(classes[kid].field_types[f])) {
            bytes({0x48,0xc7,0x81}); word((max_fields+f+1)*8);
            word(sq_type(defaults[f]) == OT_NULL ? AK_NULL : AK_FLOAT);
        }
        const auto value = bits(defaults[f]);
        if(sqjit_native_is_int32(value)) {
            bytes({0x48,0xc7,0x81}); word((f+1)*8); word(value);
        } else {
            ok &= sqjit_native_emit_mov_rdx_i64(&buf, value);
            bytes({0x48,0x89,0x91}); word((f+1)*8);
        }
    }
}

bool X64Arena::field(const AType &obj, SQString *key, SQInteger src, SQInteger value, bool floating,
                     SQOpcode op, bool address)
{
    if(obj.kind == AK_OBJ) {
        auto reg=field_register(obj.mask,key);
        if(reg>=0) {
            if(!floating || address) return false;
            if(obj.nullable) { load(src); nonzero(); }
            if(value<0) read_field_reg(reg);
            else {
                ok &= sqjit_native_emit_mov_xmm0_local_float(&buf,value);
                write_field_reg(reg);
            }
            return ok;
        }
    }
    SQInteger index = -1;
    if(obj.kind == AK_TBL) {
        auto it = record_fields.find(key);
        if(it == record_fields.end()) return false;
        index = it->second.index;
    } else for(size_t k = 0; k < classes.size(); ++k) {
        if(!(obj.mask & (1u << k))) continue;
        const auto &fields = classes[k].field_map;
        auto it = fields.find(key);
        if(it == fields.end() || (index >= 0 && index != it->second)) return false;
        index = it->second;
    }
    if(index < 0) return false;
    if(receiver != src) {
        load(src);
        if(obj.nullable) nonzero();
        bytes({0x49,0x03,0x45,offsetof(SQJitObjArena,obj_mem),0x49,0x89,0xc2}); // r10 = obj_mem + handle
        receiver = src;
        array_key = nullptr;
    }
    if(value >= 0) array_key = nullptr;
    if(obj.kind == AK_TBL) {
        // BT tests a field before a read or assignment. Only a new-slot
        // operation may create the field. A missing read replays in the VM.
        bytes({0x41,0x0f,0xba,(unsigned char)(op == _OP_NEWSLOT ? 0x2a : 0x22),
               (unsigned char)index}); // bts/bt dword [r10],index
        if(op == _OP_EXISTS) return sqjit_native_emit_setcc_rax(&buf, 0x92);
        if(op != _OP_NEWSLOT) guard(SQ_JIT_JCC_AE);
    }
    // Load or store RAX/XMM0 directly at [r10 + field offset].
    const auto offset = (index+1)*8;
    if(address) {
        bytes({0x49,0x8d,0x92}); word(offset); // rdx = &receiver.field
        return ok;
    }
    if(floating) {
        if(value >= 0) ok &= sqjit_native_emit_mov_xmm0_local_float(&buf, value);
        bytes({0xf2,0x41,0x0f,(unsigned char)(value < 0 ? 0x10 : 0x11)});
    } else {
        if(value >= 0) load(value);
        bytes({0x49,(unsigned char)(value < 0 ? 0x8b : 0x89)});
    }
    if(offset <= 127) bytes({0x42,(unsigned char)offset});
    else { bytes({0x82}); word(offset); }
    return ok;
}

// RAX points at the current array descriptor until the next allocation.
void X64Arena::array(SQInteger slot)
{
    if(slot >= 0) load(slot);
    nonzero();
    ok &= sqjit_native_emit_imul_rax_i32(&buf, sizeof(SQJitArenaArr));
    bytes({0x49,0x03,0x45,offsetof(SQJitObjArena,arrs)});
}

// The planner requires a single key kind for every alias of a table.
// When all possible literals fit in the inline storage, their canonical
// IDs are collision-free. Keep the key for computed string lookups too.
// RAX holds the table address, RDX the slot and RCX the literal or value.
void X64Arena::literal_table(SQOpcode op, SQInteger table, SQInteger key, SQInteger value,
                             SQInteger fixed_key)
{
    load(table);
    ok &= sqjit_native_emit_imul_rax_i32(&buf, sizeof(SQJitArenaIntTbl));
    bytes({0x49,0x03,0x45,offsetof(SQJitObjArena,tbls)});
    if(fixed_key) ok &= sqjit_native_emit_mov_rcx_imm64(&buf, fixed_key);
    else ok &= sqjit_native_emit_mov_rcx_mem(&buf, key);
    bytes({0x48,0x8b,0x51,offsetof(ArenaLiteral,slot)}); // mov rdx,[rcx+slot]
    if(op == _OP_EXISTS) {
        bytes({0x0f,0xb6,0x84,0x10}); word(offsetof(SQJitArenaIntTbl,inline_states));
        return;
    }
    bytes({0x80,0xbc,0x10}); word(offsetof(SQJitArenaIntTbl,inline_states)); bytes({1});
    if(op == _OP_NEWSLOT) {
        // CMP state,1 sets carry only for a previously empty slot.
        bytes({0x48,0x83,0x50,offsetof(SQJitArenaIntTbl,count),0}); // adc count,0
        bytes({0x48,0x89,0x8c,0xd0}); word(offsetof(SQJitArenaIntTbl,inline_keys));
        bytes({0xc6,0x84,0x10}); word(offsetof(SQJitArenaIntTbl,inline_states)); bytes({1});
    } else guard(SQ_JIT_JCC_NE);
    if(op == _OP_DELETE) {
        bytes({0x48,0xff,0x48,offsetof(SQJitArenaIntTbl,count)});
        bytes({0xc6,0x84,0x10}); word(offsetof(SQJitArenaIntTbl,inline_states)); bytes({0});
    }
    if(op == _OP_SET || op == _OP_NEWSLOT) {
        ok &= sqjit_native_emit_mov_rcx_mem(&buf,value);
        bytes({0x48,0x89,0x8c,0xd0}); word(offsetof(SQJitArenaIntTbl,inline_vals));
    } else {
        bytes({0x48,0x8b,0x84,0xd0}); word(offsetof(SQJitArenaIntTbl,inline_vals));
    }
}

// For a literal table the VM can tell us its exact traversal order once.
// All structural writes must be part of the same straight-line initializer.
// SET can update values during iteration, so read each one at its actual turn.
bool X64Arena::table_order(const ArenaUnit &unit, uint32_t mask, std::vector<SQInteger> &order)
{
    if(!mask || (mask & (mask-1))) return false;
    SQInteger alloc = -1, last = -1;
    SQObjectPtr shape;
    for(SQInteger ip = 0; ip < unit.proto->_ninstructions; ++ip) {
        auto site = unit.tbl_site_at[ip];
        if(site < 0 || (1u << site) != mask) continue;
        const auto &i = unit.proto->_instructions[ip];
        if(i._arg1 < 0 || i._arg1 > 512) return false;
        alloc = ip;
        shape = SQTable::Create(unit.proto->_sharedstate, i._arg1);
    }
    if(alloc < 0) return false;
    auto slot = unit.proto->_instructions[alloc]._arg0;
    for(const auto &other : units) {
        for(SQInteger ip = 0; ip < other.proto->_ninstructions; ++ip) {
            const auto &i = other.proto->_instructions[ip];
            if(other.state[ip].empty() || (i.op != _OP_NEWSLOT && i.op != _OP_DELETE)) continue;
            const auto &recv = other.state[ip][i._arg1];
            if(recv.kind != AK_TBL || !(recv.mask & mask)) continue;
            const auto &key = other.state[ip][i._arg2];
            if(&other != &unit || ip <= alloc || i.op != _OP_NEWSLOT || i._arg1 != slot ||
               recv.mask != mask || key.kind != AK_STR_LIT || !key.str_lit) return false;
            _table(shape)->NewSlot(SQObjectPtr(key.str_lit), SQObjectPtr());
            last = ip;
        }
    }
    if(last < 0) return false;
    for(SQInteger ip = alloc+1; ip <= last; ++ip) {
        const auto &f = unit.analysis.facts[ip];
        if(unit.analysis.leaders[ip] || !f.fallthrough || f.target >= 0 || f.writes.test(slot)) return false;
    }
    SQObjectPtr key, value;
    SQInteger index = 0;
    while((index = _table(shape)->Next(false, index, key, value)) != -1) order.push_back(bits(key));
    return !order.empty();
}

bool X64Arena::invoke(const ArenaUnit &caller, SQInteger ip)
{
    const auto &i = caller.proto->_instructions[ip];
    const auto &st = caller.state[ip];
    const auto &fn = st[i._arg1];
    const auto base = i._arg2;
    const auto &recv = st[base];
    // A callee may overwrite its parameters and use all higher slots.
    // Preserve a live caller suffix and the saved array mark in scratch.
    auto reusable = [&]() {
        if(caller.rewind || base == 0) return false;
        for(SQInteger slot = base; slot < caller.proto->_stacksize; ++slot)
            if(slot != i._arg0 && caller.analysis.live_in[ip+1].test(slot)) return false;
        return true;
    };
    switch(fn.kind) {
    case AK_PREP_MATH: {
        // Both host ABIs take double arguments in XMM0/1. Use the same
        // audited evaluators as the interpreter and preserve operand order.
        const auto *spec = sq_native_math_spec((SQNativeMathKind)fn.ref_id);
        if(!spec || spec->nargs + 1 != i._arg3) return false;
        if(spec->nargs == 2) {
            if(st[base+2].kind == AK_INT) {
                load(base+2);
                ok &= sqjit_native_emit_convert_rax_float(&buf);
                bytes({0x66,0x0f,0x28,0xc8}); // movapd xmm1,xmm0
            } else ok &= sqjit_native_emit_mov_xmm1_local_float(&buf, base+2);
        }
        if(st[base+1].kind == AK_INT) {
            load(base+1);
            ok &= sqjit_native_emit_convert_rax_float(&buf);
        } else ok &= sqjit_native_emit_mov_xmm0_local_float(&buf, base+1);
        ok &= emit_scalar_math(buf,*spec);
        if(i.op == _OP_CALL) {
            if(i._arg0 != 255) ok &= sqjit_native_emit_mov_local_float_xmm0(&buf,i._arg0);
            return ok;
        }
        bytes({0x66,0x48,0x0f,0x7e,0xc0}); // movq rax,xmm0
        break;
    }
    case AK_PREP_BASE:
        load(base);
        call(fn.ref_id, base, reusable());
        break;
    case AK_PREP_TABLE_LEN:
        load(base);
        ok &= sqjit_native_emit_imul_rax_i32(&buf, sizeof(SQJitArenaIntTbl));
        bytes({0x49,0x03,0x45,offsetof(SQJitObjArena,tbls),0x48,0x8b,0x40,offsetof(SQJitArenaIntTbl,count)});
        break;
    case AK_PREP_STRING_LEN:
        load(base);
        static_assert(offsetof(ArenaParts,length) == offsetof(ArenaString,length), "shared length load");
        bytes({0x48,0x8b,0x40,offsetof(ArenaString,length)});
        break;
    case AK_PREP_TEXT:
        if(!text_call(i, (TextMethod)fn.ref_id)) return false;
        break;
    case AK_PREP_ARRAY_CTOR:
        ok &= sqjit_native_emit_mov_rsi_mem(&buf, base+1) && sqjit_native_emit_mov_rdx_mem(&buf, base+2);
        if(mixed_values && arr_elem_types[caller.arr_site_at[ip]].kind == AK_MIXED) {
            ok &= sqjit_native_emit_mov_rcx_imm64(&buf, st[base+2].kind);
            helper((const void *)arena_filled_numbers);
        } else helper((const void *)arena_filled_array);
        break;
    case AK_PREP_CTOR: {
        const auto uid = classes[fn.ref_id].ctor_unit;
        const bool direct = initializers.count(fn.ref_id);
        allocate(fn.ref_id, direct ? base : -1);
        if(uid >= 0 && !direct) {
            store(scratch);
            call(uid, base);
            load(scratch);
        }
        break;
    }
    case AK_PREP_METHOD: {
        if(recv.kind != AK_OBJ || !recv.mask || (recv.mask & ~fn.mask)) return false;
        load(base);
        if(recv.nullable) nonzero();
        uint32_t mask = recv.mask;
        const bool dispatch = (mask & (mask - 1)) != 0;
        if(dispatch) {
            bytes({0x49,0x8b,0x4d,offsetof(SQJitObjArena,obj_mem)});
            bytes({0x48,0x8b,0x0c,0x01}); // rcx = class id
        }
        std::vector<SQInteger> done;
        const bool float_result = i.op == _OP_CALL && i._arg0 != 255 &&
            ip+1 < caller.proto->_ninstructions && !caller.state[ip+1].empty() &&
            caller.state[ip+1][i._arg0].kind == AK_FLOAT && !caller.state[ip+1][i._arg0].nullable;
        for(size_t k = 0; k < classes.size(); ++k) {
            if(!(mask & (1u << k))) continue;
            auto &methods = classes[k].method_unit;
            auto it = methods.find(fn.str_lit);
            if(it == methods.end()) return false;
            mask &= ~(1u << k);
            SQInteger next = -1;
            if(mask) {
                ok &= sqjit_native_emit_cmp_rcx_i32(&buf, k);
                next = jump(SQ_JIT_JCC_NE);
            }
            call(it->second, base, reusable(),float_result);
            if(mask) {
                done.push_back(jump());
                bind(next, buf.size);
            }
        }
        for(auto pos : done) bind(pos, buf.size);
        if(float_result) return ok && sqjit_native_emit_mov_local_float_xmm0(&buf,i._arg0);
        break;
    }
    case AK_PREP_FREE: {
        if(recv.kind != AK_ROOT) return false;
        auto &target = units[fn.ref_id];
        auto *callee = target.proto;
        const bool reuse = reusable();
        // A pure numeric leaf can operate directly on the dead argument
        // window. Keep its result and live caller values in XMM registers
        // across separate returns, just as in a standalone loop region.
        const SQInteger end = buf.local_base + base + SQJitLeafPlan::MAX_SLOTS + 2;
        if(reuse && i.op == _OP_CALL && i._arg0 < base && buf.cache_floats &&
           !mixed_values && target.ret_type.kind == AK_FLOAT && !target.ret_type.nullable &&
           callee->_ninstructions <= inline_budget && end <= mark_slot &&
           SQJitLeafPlan::Eligible(callee)) {
            std::vector<SQJitSlotKind> args(i._arg3, SQ_JIT_SLOT_UNKNOWN);
            for(SQInteger n = 1; n < i._arg3; ++n) {
                const auto &arg = st[base+n];
                if(arg.nullable) continue;
                if(arg.kind == AK_INT) args[n] = SQ_JIT_SLOT_INT;
                if(arg.kind == AK_FLOAT) args[n] = SQ_JIT_SLOT_FLOAT;
                if(arg.kind == AK_BOOL) args[n] = SQ_JIT_SLOT_BOOL;
            }
            SQJitLeafPlan plan;
            if(plan.Build(callee, args) && plan.return_kind == SQ_JIT_SLOT_FLOAT) {
                frame_slots = std::max(frame_slots, end);
                inline_budget -= callee->_ninstructions;
                rax_end = -1;
                return sqjit_x64_inline_leaf(buf, callee, plan, base, i._arg0,
                    [&]() { guard(SQ_JIT_JCC_NE); return ok; }, -1);
            }
        }
        imm(0);
        call(fn.ref_id, base, reuse);
        break;
    }
    case AK_PREP_ARR:
        if(fn.ref_id == 1) {
            if(auto *a = descriptor(recv, ip)) {
                bytes({0x49,0x8b,0x85}); word(a->offset + offsetof(SQJitArenaArr,len));
            } else {
                array(base);
                bytes({0x48,0x8b,0x40,offsetof(SQJitArenaArr,len)});
            }
        } else if(fn.ref_id == 3) {
            array(base);
            bytes({0x48,0x8b,0x48,offsetof(SQJitArenaArr,len),0x48,0x85,0xc9});
            guard(SQ_JIT_JCC_E); // empty pop must raise in the VM
            bytes({0x48,0xff,0xc9,0x48,0x89,0x48,offsetof(SQJitArenaArr,len)});
            bytes({0x48,0x8b,0x00,0x48,0x8b,0x04,0xc8}); // data[--len]
        } else if(fn.ref_id == 0) {
            append(recv, ip, base, base+1);
            if(i._arg0 != 255) load(base);
        } else {
            auto uid = st[base+1].ref_id;
            if(uid < 0 || (size_t)uid >= units.size()) return false;
            const auto &cmp = units[uid];
            // No stores, nested calls, allocations, or root-table reads.
            if(cmp.analysis.live_in[0].test(0)) return false;
            for(SQInteger ip = 0; ip < cmp.proto->_ninstructions; ++ip)
                if((cmp.analysis.facts[ip].effects & SQ_BC_MUTATE) ||
                    cmp.proto->_instructions[ip].op == _OP_NEWOBJ ||
                    cmp.proto->_instructions[ip].op == _OP_APPENDARRAY) return false;
            ok &= sqjit_native_emit_mov_rsi_mem(&buf, base);
            bytes({0x48,0x8d,0x15}); // lea rdx,[rip+comparator_bridge]
            bridges.push_back({buf.size, uid}); word(0);
            helper((const void *)arena_sort);
        }
        break;
    case AK_PREP_NUM:
        if(!numeric(recv.kind)) return false;
        load(base);
        if(fn.ref_id == 0 && recv.kind == AK_INT) {
            ok &= sqjit_native_emit_convert_rax_float(&buf);
            bytes({0x66,0x48,0x0f,0x7e,0xc0}); // movq rax,xmm0
        } else if(fn.ref_id == 1 && recv.kind == AK_FLOAT) {
            ok &= sqjit_native_emit_mov_xmm0_local_float(&buf, base);
            bytes({0xf2,0x48,0x0f,0x2c,0xc0}); // cvttsd2si rax,xmm0
            ok &= sqjit_native_emit_mov_rcx_imm64(&buf, INT64_MIN);
            bytes({0x48,0x39,0xc8});
            guard(SQ_JIT_JCC_E);
        }
        break;
    default: return false;
    }
    if(i.op == _OP_CALL && i._arg0 != 255) store(i._arg0);
    return ok;
}

// A descriptor has a stable address when every allocation executes once
// in a straight-line prefix and the descriptor table never grows. An array
// can still resize its own data. Track those sites through every alias.
bool X64Arena::find_fixed_arrays(std::vector<SQInteger> &reset)
{
    constexpr size_t descriptors = sizeof(SQJitObjArena::arr_inline)/sizeof(SQJitArenaArr);
    constexpr SQInteger elements = sizeof(SQJitArenaArr::inline_data)/sizeof(SQInteger);
    if(units.size() != 1 || arr_elem_types.empty() || arr_elem_types.size() >= descriptors) return false;
    const auto &u = units.front();
    auto *p = u.proto;
    SQInteger prefix = p->_ninstructions;
    uint32_t resized = 0;
    for(SQInteger ip=0; ip<p->_ninstructions; ++ip) {
        const auto target = u.analysis.facts[ip].target;
        if(target >= 0) prefix = std::min(prefix, std::min(ip, target));
        if(u.state[ip].empty()) continue;
        const auto &i = p->_instructions[ip];
        if(i.op != _OP_CALL && i.op != _OP_TAILCALL) continue;
        const auto &fn = u.state[ip][i._arg1];
        if(fn.kind == AK_PREP_ARR && (fn.ref_id == 0 || fn.ref_id == 3))
            resized |= u.state[ip][i._arg2].mask;
    }
    SQInteger next = 1, temporary = -1;
    for(SQInteger ip=0; ip<p->_ninstructions; ++ip) {
        if(u.state[ip].empty()) continue;
        const auto &i = p->_instructions[ip];
        const auto site = u.arr_site_at[ip];
        if(site >= 0) {
            auto &a = fixed_arrays[1u << site];
            a.tagged = arr_elem_types[site].kind == AK_MIXED;
            a.offset = offsetof(SQJitObjArena,arr_inline) + next++ * sizeof(SQJitArenaArr);
            if(ip >= prefix) {
                // A single loop-local [] can reuse its capacity. The rewind
                // proof excludes surviving aliases. An inner backedge must
                // never execute this allocation twice between rewinds.
                if(temporary >= 0 || text_storage || reset[prefix] <= 0 || i.op != _OP_NEWOBJ) return false;
                for(SQInteger at=ip; at<p->_ninstructions; ++at) {
                    const auto dest = u.analysis.facts[at].target;
                    if(dest > prefix && dest <= ip) return false;
                }
                temporary = ip;
                resized |= 1u << site;
                continue;
            }
            if(i.op != _OP_NEWOBJ) {
                if(i.op != _OP_CALL || u.state[ip][i._arg1].kind != AK_PREP_ARRAY_CTOR) return false;
                // array(count, fill) with a dominating literal count.
                auto slot = i._arg2+1;
                SQInteger at = ip-1;
                while(at >= 0 && !u.analysis.facts[at].writes.test(slot)) --at;
                if(at < 0 || p->_instructions[at].op != _OP_LOADINT ||
                   p->_instructions[at]._arg0 != slot) return false;
                a.length = sqjit_loadint_value(p->_instructions[at]);
                if(a.length < 0 || a.length > (1 << 20)) return false;
            }
        } else if(i.op == _OP_APPENDARRAY) {
            const auto &recv = u.state[ip][i._arg0];
            auto entry = fixed_arrays.find(recv.mask);
            if(ip >= prefix || recv.nullable || entry == fixed_arrays.end()) {
                resized |= recv.mask;
                continue;
            }
            ++entry->second.length;
        } else continue;
        fixed_start = ip+1;
    }
    if(fixed_arrays.size() != arr_elem_types.size()) return false;
    for(auto &item : fixed_arrays) {
        auto &a = item.second;
        if(resized & item.first) a.length = -1;
        if(a.tagged && (a.length < 0 || a.length > (1 << 19))) return false;
        a.indirect = a.tagged || a.length < 0 || a.length > elements;
    }
    if(temporary >= 0) {
        reusable_array = temporary;
        fixed_start = prefix;
        reset[prefix] = -1;
    }
    return true;
}

const X64Arena::FixedArray *X64Arena::descriptor(const AType &recv, SQInteger ip) const
{
    if(ip < fixed_start || recv.nullable || fixed_arrays.empty()) return nullptr;
    const auto pos = fixed_arrays.find(recv.mask);
    return pos == fixed_arrays.end() ? nullptr : &pos->second;
}

void X64Arena::append(const AType &recv, SQInteger ip, SQInteger slot, SQInteger value, SQInteger literal)
{
    SQInteger done = -1;
    if(auto *a = descriptor(recv, ip)) {
        // The branch flushes cached FP values before either path reads
        // their bits. Only the cold growth path can move the data buffer.
        bytes({0x49,0x8b,0x8d}); word(a->offset + offsetof(SQJitArenaArr,len));
        bytes({0x49,0x3b,0x8d}); word(a->offset + offsetof(SQJitArenaArr,cap));
        auto grow = jump(SQ_JIT_JCC_AE);
        bytes({0x49,0x8b,0x95}); word(a->offset + offsetof(SQJitArenaArr,data));
        if(value >= 0) load(value); else imm(literal);
        bytes({0x48,0x89,0x04,0xca,0x48,0xff,0xc1}); // data[len++] = rax
        bytes({0x49,0x89,0x8d}); word(a->offset + offsetof(SQJitArenaArr,len));
        done = jump();
        bind(grow,buf.size);
    }
    ok &= sqjit_native_emit_mov_rsi_mem(&buf, slot);
    ok &= value >= 0 ? sqjit_native_emit_mov_rdx_mem(&buf, value) : sqjit_native_emit_mov_rdx_i64(&buf, literal);
    helper((const void *)arena_arr_append);
    if(done >= 0) bind(done,buf.size);
}

bool X64Arena::fixed_access(const ArenaUnit &u, SQInteger ip, SQInteger src, bool writing)
{
    const auto *fixed = descriptor(u.state[ip][src], ip);
    if(!fixed) return false;
    const auto &a = *fixed;
    const auto &i = u.proto->_instructions[ip];
    SQInteger key = 0;
    bool indexed = false;
    if(i.op == _OP_GETK) key = _integer(u.proto->_literals[i._arg1]);
    else indexed = !sqjit_previous_loads_int_const(u.proto, u.analysis, ip, i._arg2, &key);
    if(a.length < 0) {
        ok &= indexed ? sqjit_native_emit_mov_rcx_mem(&buf,i._arg2) : sqjit_native_emit_mov_rcx_imm64(&buf,key);
        bytes({0x49,0x3b,0x8d}); word(a.offset + offsetof(SQJitArenaArr,len));
        guard(SQ_JIT_JCC_AE);
        indexed = true;
    } else if(indexed) {
        ok &= sqjit_native_emit_mov_rcx_mem(&buf,i._arg2) && sqjit_native_emit_cmp_rcx_i32(&buf,a.length);
        guard(SQ_JIT_JCC_AE);
    } else if(key < 0 || key >= a.length) return false;
    if(a.indirect) {
        bytes({0x49,0x8b,0x95}); word(a.offset + offsetof(SQJitArenaArr,data)); // rdx = [r13 + data offset]
    }
    const auto dst = i._arg0, value = i._arg3;
    if(a.tagged) {
        // RDX holds the payload base, RCX the checked index. A second
        // parallel lane preserves all integer and IEEE payload bits.
        if(!indexed) ok &= sqjit_native_emit_mov_rcx_imm64(&buf,key);
        if(writing) {
            load(value);
            bytes({0x48,0x89,0x04,0xca});
            if(dst != 255) store(dst);
            const auto kind = u.state[ip][value].kind;
            if(kind == AK_MIXED) load(kind_slot(value)); else imm(kind);
            bytes({0x48,0x89,0x84,0xca}); word(a.length*8);
            if(dst != 255 && kind == AK_MIXED) store(kind_slot(dst));
        } else {
            bytes({0x48,0x8b,0x04,0xca});
            store(dst);
            bytes({0x48,0x8b,0x84,0xca}); word(a.length*8);
            store(kind_slot(dst));
        }
        return true;
    }
    auto address = [&]() {
        if(a.indirect) {
            if(indexed) bytes({0x04,0xca}); // [rdx+rcx*8]
            else { bytes({0x82}); word(key*8); }
        } else {
            if(indexed) bytes({0x84,0xcd}); // [r13+rcx*8+disp32]
            else bytes({0x85});            // [r13+disp32]
            word(a.offset + offsetof(SQJitArenaArr,inline_data) + key*8);
        }
    };
    if(i.op == _OP_INC || i.op == _OP_PINC) {
        // Only unused increment results take this path.
        bytes({(unsigned char)(a.indirect ? 0x48 : 0x49),0x83});
        address();
        bytes({value});
        return true;
    }
    const bool fp = writing ? u.state[ip][value].kind == AK_FLOAT :
        (ip+1 < u.proto->_ninstructions && !u.state[ip+1].empty() && u.state[ip+1][dst].kind == AK_FLOAT);
    if(fp) {
        if(writing) ok &= sqjit_native_emit_mov_xmm0_local_float(&buf, value);
        bytes({0xf2});
        if(!a.indirect) bytes({0x41});
        bytes({0x0f,(unsigned char)(writing ? 0x11 : 0x10)});
    } else {
        if(writing) load(value);
        bytes({(unsigned char)(a.indirect ? 0x48 : 0x49),(unsigned char)(writing ? 0x89 : 0x8b)});
    }
    address();
    if(writing) { if(dst != 255) copy(dst, value); }
    else if(fp) ok &= sqjit_native_emit_mov_local_float_xmm0(&buf, dst);
    else store(dst);
    return true;
}

// Integer pairs must perform integer arithmetic before any conversion.
// A null operand replays in the interpreter to raise the ordinary error.
void X64Arena::mixed_binary(const SQInstruction &i, const std::vector<AType> &st)
{
    const SQInteger dst = i._arg0, left = i._arg2, right = i._arg1;
    const bool always_float = st[left].kind == AK_FLOAT || st[right].kind == AK_FLOAT;
    static_assert(AK_NULL < AK_INT && AK_INT < AK_FLOAT, "numeric tag order");
    auto compare_tag = [&](SQInteger r) {
        load(kind_slot(r));
        ok &= sqjit_native_emit_cmp_rax_i32(&buf, AK_INT);
    };
    SQInteger done = -1;
    if(!always_float) {
        // Flush before the split so both arms see the same frame, even
        // when an operand and destination share a bytecode register.
        ok &= sqjit_native_flush_float_cache(&buf);
        SQInteger use_float[2], count = 0;
        for(auto r : {left, right}) if(st[r].kind == AK_MIXED) {
            compare_tag(r);
            guard(SQ_JIT_JCC_B);
            use_float[count++] = jump(SQ_JIT_JCC_NE);
        }
        load(left);
        if(i.op == _OP_ADD) ok &= sqjit_native_emit_add_rax_mem(&buf,right);
        else if(i.op == _OP_SUB) ok &= sqjit_native_emit_sub_rax_mem(&buf,right);
        else ok &= sqjit_native_emit_imul_rax_mem(&buf,right);
        store(dst);
        constant(kind_slot(dst), AK_INT);
        done = jump();
        for(SQInteger n=0; n<count; ++n) bind(use_float[n],buf.size);
    }
    auto as_double = [&](SQInteger r) {
        if(st[r].kind == AK_FLOAT) {
            ok &= sqjit_native_emit_mov_xmm0_local_float(&buf,r);
        } else if(st[r].kind == AK_INT) {
            load(r);
            ok &= sqjit_native_emit_convert_rax_float(&buf);
        } else {
            compare_tag(r);
            guard(SQ_JIT_JCC_B);
            load(r); // MOV preserves the tag comparison
            bytes({0x66,0x48,0x0f,0x6e,0xc0}); // movq xmm0,rax
            auto skip = jump(SQ_JIT_JCC_NE);
            ok &= sqjit_native_emit_convert_rax_float(&buf);
            bind(skip,buf.size);
        }
    };
    as_double(right);
    bytes({0x66,0x0f,0x28,0xc8}); // xmm1 = right
    as_double(left);
    bytes({0xf2,0x0f,(unsigned char)(i.op == _OP_ADD ? 0x58 : i.op == _OP_SUB ? 0x5c : 0x59),0xc1});
    if(always_float) ok &= sqjit_native_emit_mov_local_float_xmm0(&buf,dst);
    else {
        bytes({0x66,0x48,0x0f,0x7e,0xc0}); // movq rax,xmm0
        store(dst);
        constant(kind_slot(dst), AK_FLOAT);
        bind(done,buf.size);
    }
}

// Rank word slots by use in loops. A private call takes its arguments from
// memory and a table iterator can write through an address. Keep those slots
// and any slot read as a float in the ordinary frame.
void X64Arena::pin_slots(const ArenaUnit &u)
{
    auto *p = u.proto;
    SQSlotSet excluded;
    // Inlined loops borrow caller-saved registers only for leaf bytecode.
    // Arguments already reside in the shared frame. Leave them there.
    if(inline_depth)
        for(SQInteger n=0; n<p->_nparameters; ++n) excluded.set(n);
    std::vector<SQInteger> scores(p->_stacksize);
    std::vector<int> depth(p->_ninstructions+1);
    for(SQInteger ip=0; ip<p->_ninstructions; ++ip) {
        const auto target = u.analysis.facts[ip].target;
        if(target >= 0 && target <= ip) { ++depth[target]; --depth[ip+1]; }
    }
    int level = 0;
    for(SQInteger ip=0; ip<p->_ninstructions; ++ip) {
        level += depth[ip];
        if(u.state[ip].empty()) continue;
        const auto &i = p->_instructions[ip];
        const auto &f = u.analysis.facts[ip];
        if(inline_depth) {
            // RSI, RDI and R8 are unused by these lowerings. A helper,
            // division by a constant or nested call could clobber them.
            switch(i.op) {
            case _OP_MOVE: case _OP_DMOVE: case _OP_INCL: case _OP_PINCL:
            case _OP_LOAD: case _OP_LOADINT: case _OP_DLOAD: case _OP_LOADFLOAT:
            case _OP_SUB: case _OP_MUL: case _OP_BITW: case _OP_NEG:
            case _OP_JCMP: case _OP_JMP: case _OP_RETURN: case _OP_LINE: break;
            case _OP_ADD:
                if(!numeric(u.state[ip][i._arg2].kind)) return;
                break;
            case _OP_GETK: case _OP_GET: case _OP_SET: {
                const auto kind = u.state[ip][i.op == _OP_GETK ? i._arg2 : i._arg1].kind;
                if(kind != AK_OBJ && kind != AK_ARR) return;
                break;
            }
            default: return;
            }
        }
        if(i.op == _OP_CALL || i.op == _OP_TAILCALL)
            for(SQInteger n = 1; n<i._arg3; ++n) excluded.set(i._arg2+n);
        if(i.op == _OP_FOREACH) excluded.set(i._arg2+1);
        for(SQInteger n=0; n<p->_stacksize; ++n) {
            if(u.state[ip][n].kind == AK_FLOAT || (mixed_values && u.state[ip][n].kind == AK_MIXED)) excluded.set(n);
            if(level) scores[n] += (2*f.reads.test(n) + f.writes.test(n)) * (1 << std::min(level*3,12));
        }
    }
    for(auto &slot : buf.pinned_slots) {
        slot = -1;
        for(SQInteger n=0; n<p->_stacksize; ++n)
            if(!excluded.test(n) && scores[n] && (slot < 0 || scores[n] > scores[slot])) slot = n;
        if(slot >= 0) excluded.set(slot);
    }
    if(inline_depth && buf.pinned_slots[0] >= 0) {
        buf.integer_registers.assign(p->_stacksize, -1);
        for(int n=0; n<3 && buf.pinned_slots[n]>=0; ++n)
            buf.integer_registers[buf.pinned_slots[n]] = 6+n;
    }
}

// Fold a field read into its only use as an indexed receiver. The intervening
// index calculation must preserve the two volatile registers and cannot call
// out, branch, change the array, or need a materialized handle.
SQInteger X64Arena::indexed_use(const ArenaUnit &u, SQInteger ip, SQInteger slot)
{
    for(SQInteger n=ip+1; n<u.proto->_ninstructions && n<=ip+8; ++n) {
        if(u.analysis.leaders[n] || u.state[n].empty()) break;
        const auto &i = u.proto->_instructions[n];
        const auto &f = u.analysis.facts[n];
        if(f.reads.test(slot)) {
            if((i.op == _OP_GET || i.op == _OP_SET) && i._arg1 == slot &&
               i._arg2 != slot && (i.op != _OP_SET || i._arg3 != slot) &&
               u.state[n][slot].kind == AK_ARR &&
               (f.kills.test(slot) || !u.analysis.live_in[n+1].test(slot))) return n;
            break;
        }
        if(f.writes.test(slot)) break;
        if(i.op == _OP_LOADINT || i.op == _OP_LINE) continue;
        if((i.op != _OP_ADD && i.op != _OP_SUB && i.op != _OP_BITW) ||
           u.state[n][i._arg1].kind != AK_INT || u.state[n][i._arg2].kind != AK_INT) break;
    }
    return -1;
}

bool X64Arena::emit(ArenaUnit &u, SQInteger ip, SQJitX64FloatLoops &loops, bool walking)
{
    const auto &i = u.proto->_instructions[ip];
    const auto &st = u.state[ip];
    const SQInteger d = i._arg0, b = i._arg1, c = i._arg2, e = i._arg3;
    // Only find produces nullable integers. Its result is either a valid
    // nonnegative index (including zero) or -1. A null comparison consumes
    // the sentinel directly. All other uses replay the VM on a miss.
    if(optional_fields && (i.op == _OP_ADD || i.op == _OP_SUB || i.op == _OP_MUL || i.op == _OP_DIV)) {
        for(SQInteger r : {b,c}) if(optional_number(st[r])) {
            load(kind_slot(r));
            ok &= sqjit_native_emit_cmp_rax_i32(&buf,AK_FLOAT);
            guard(SQ_JIT_JCC_NE);
        }
    }
    if(text_methods & (1u << TEXT_FIND)) {
        bool compare_null = (i.op == _OP_EQ || i.op == _OP_NE) &&
            (st[c].kind == AK_NULL || (e ? sq_type(u.proto->_literals[b]) == OT_NULL : st[b].kind == AK_NULL));
        if(!compare_null) for(SQInteger slot = 0; slot < u.proto->_stacksize; ++slot) {
            if(st[slot].kind == AK_INT && st[slot].nullable && u.analysis.facts[ip].reads.test(slot)) {
                load(slot);
                ok &= sqjit_native_emit_cmp_rax_i32(&buf, -1);
                guard(SQ_JIT_JCC_E);
            }
        }
    }
    auto branch = [&](int cc) {
        const auto target = u.analysis.facts[ip].target;
        SQInteger patch = -1;
        if(i.op == _OP_JMP) ok &= loops.Jump(target, buf, &patch);
        else if(i.op == _OP_JCMP || i.op == _OP_JZ || i.op == _OP_FOREACH)
            ok &= loops.Condition(ip, buf, (SQJitNativeJcc)cc, &patch);
        else patch = jump(cc);
        branches.push_back({patch, target});
    };
    // A field key is resolved to a displacement at compile time. It needs
    // no runtime slot if that access is its only use in this basic block.
    auto field_key = [&](SQInteger slot) {
        for(SQInteger n=ip+1; n<u.proto->_ninstructions && n<=ip+24; ++n) {
            if(u.analysis.leaders[n] || u.state[n].empty()) break;
            const auto &f = u.analysis.facts[n];
            if(f.reads.test(slot)) {
                const auto &use = u.proto->_instructions[n];
                if(use.op == _OP_COMPARITH)
                    return use._arg2 == slot && u.state[n][(uint32_t)use._arg1>>16].kind == AK_OBJ &&
                        (f.kills.test(slot) || !u.analysis.live_in[n+1].test(slot));
                if(use.op == _OP_PREPCALL)
                    return use._arg1 == slot && use._arg2 != slot &&
                        (f.kills.test(slot) || !u.analysis.live_in[n+1].test(slot));
                return (use.op == _OP_GET || use.op == _OP_SET) &&
                    use._arg2 == slot && use._arg1 != slot &&
                    (use.op != _OP_SET || use._arg3 != slot) &&
                    u.state[n][use._arg1].kind == AK_OBJ &&
                    (f.kills.test(slot) || !u.analysis.live_in[n+1].test(slot));
            }
            if(f.writes.test(slot)) break;
        }
        return false;
    };
    auto literal_value = [&](SQInteger dst, SQInteger id) {
        const auto &v = u.proto->_literals[id];
        if(sq_type(v) == OT_STRING && field_key(dst)) return;
        if(buf.cache_floats && sq_type(v) == OT_FLOAT)
            float_literal(dst,bits(v));
        else constant(dst, bits(v));
    };
    auto floating = [&](SQInteger slot, AKind kind, SQInteger tmp) {
        if(kind == AK_FLOAT) return slot;
        load(slot);
        ok &= sqjit_native_emit_convert_rax_float(&buf) && sqjit_native_emit_mov_local_float_xmm0(&buf, tmp);
        return tmp;
    };
    auto truth = [&](SQInteger src) {
        const auto kind = st[src].kind;
        if(kind == AK_NULL || kind == AK_INT || kind == AK_BOOL || handle(kind) || kind == AK_FLOAT) {
            load(src);
            if(kind == AK_FLOAT) bytes({0x48,0xd1,0xe0}); // ignore sign of zero, NaN is true
            else ok &= sqjit_native_emit_test_rax_rax(&buf);
        } else ok = false;
    };
    switch(i.op) {
    case _OP_LINE: break;
    case _OP_JMP: branch(0); break;
    case _OP_GETBASE: constant(d, 0); break;
    case _OP_LOADINT: {
        // The next instruction can consume the immediate directly. Only
        // omit its store when no other path needs the slot's new value.
        SQInteger value = sqjit_loadint_value(i);
        if(ip+1 < u.proto->_ninstructions && !u.analysis.leaders[ip+1]) {
            const auto &next = u.proto->_instructions[ip+1];
            const auto &facts = u.analysis.facts[ip+1];
            if(next._arg1 == d && next._arg2 != d &&
               (facts.kills.test(d) || !u.analysis.live_in[ip+2].test(d)) &&
               (next.op == _OP_BITW ||
                ((next.op == _OP_MOD || next.op == _OP_DIV) && value > 0) ||
                ((next.op == _OP_ADD || next.op == _OP_SUB || next.op == _OP_MUL) &&
                 sqjit_native_is_int32(value))) && st[next._arg2].kind == AK_INT) break;
            if(next.op == _OP_JCMP && next._arg0 == d && next._arg2 != d &&
               st[next._arg2].kind == AK_INT && sqjit_native_is_int32(value) &&
               !u.analysis.live_in[ip+2].test(d) && !u.analysis.live_in[facts.target].test(d)) break;
            if(next.op == _OP_GET && next._arg2 == d && next._arg1 != d &&
               (facts.kills.test(d) || !u.analysis.live_in[ip+2].test(d)) &&
               st[next._arg1].kind == AK_ARR) break;
        }
        constant(d, value);
        break;
    }
    case _OP_LOADBOOL: constant(d, b != 0); break;
    case _OP_LOADNULLS:
        for(SQInteger n = 0; n < b; ++n) constant(d+n, 0);
        break;
    case _OP_LOAD: case _OP_DLOAD:
        literal_value(d, b);
        if(i.op == _OP_DLOAD) literal_value(c, e);
        break;
    case _OP_MOVE: case _OP_DMOVE:
        if(st[b].kind == AK_MIXED || optional_number(st[b])) copy(kind_slot(d), kind_slot(b));
        if(st[b].kind == AK_FLOAT) ok &= sqjit_native_emit_copy_float(&buf, d, b);
        else copy(d, b);
        if(i.op == _OP_DMOVE) {
            if(st[e == d ? b : e].kind == AK_MIXED || optional_number(st[e == d ? b : e])) copy(kind_slot(c), kind_slot(e));
            if(st[e == d ? b : e].kind == AK_FLOAT) ok &= sqjit_native_emit_copy_float(&buf, c, e);
            else copy(c, e);
        }
        break;
    case _OP_INCL: case _OP_PINCL:
        if(i.op == _OP_PINCL && d != 255 && !u.analysis.live_in[ip+1].test(d)) {
            auto increment = i;
            increment._arg0 = 255;
            return sqjit_native_emit_local_increment(&buf, increment, 0, false, scratch);
        }
        return sqjit_native_emit_local_increment(&buf, i, 0, false, scratch);
    case _OP_NEG: return sqjit_native_emit_negation(&buf, d, b, st[b].kind == AK_FLOAT);
    case _OP_BWNOT:
        load(b); ok &= sqjit_native_emit_not_rax(&buf); store(d); break;
    case _OP_BITW: {
        SQInteger v;
        const bool known = sqjit_previous_loads_int_const(u.proto, u.analysis, ip, b, &v);
        load(c);
        ok &= sqjit_native_emit_bitwise_rax(&buf, i._arg3, b, known ? &v : nullptr);
        store(d);
        break;
    }
    case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD: {
        if(st[c].kind == AK_MIXED || st[b].kind == AK_MIXED) {
            mixed_binary(i,st);
            break;
        }
        if(is_text(st[c].kind)) {
            if(i.op != _OP_ADD || !is_text(st[b].kind)) return false;
            ok &= sqjit_native_emit_mov_rsi_mem(&buf,c) && sqjit_native_emit_mov_rdx_mem(&buf,b);
            helper((const void *)arena_text_concat);
            store(d);
            break;
        }
        if(st[c].kind == AK_FLOAT || st[b].kind == AK_FLOAT) {
            auto left = floating(c, st[c].kind, scratch);
            auto right = floating(b, st[b].kind, scratch+1);
            bool dead = left == scratch || (ip+1 < u.proto->_ninstructions && !u.analysis.live_in[ip+1].test(c));
            return ok && sqjit_native_emit_float_binary(&buf, (SQOpcode)i.op, d, left, right, dead);
        }
        SQInteger v;
        const bool known = sqjit_previous_loads_int_const(u.proto, u.analysis, ip, b, &v);
        const bool small = known && sqjit_native_is_int32(v);
        load(c);
        if(i.op == _OP_ADD) ok &= small ? sqjit_native_emit_add_rax_i32(&buf,v) : sqjit_native_emit_add_rax_mem(&buf,b);
        else if(i.op == _OP_SUB) ok &= small ? sqjit_native_emit_sub_rax_i32(&buf,v) : sqjit_native_emit_sub_rax_mem(&buf,b);
        else if(i.op == _OP_MUL) ok &= small ? sqjit_native_emit_imul_rax_i32(&buf,v) : sqjit_native_emit_imul_rax_mem(&buf,b);
        else if(known && v > 0) ok &= sqjit_native_emit_divmod_constant(&buf, v, i.op == _OP_MOD);
        else {
            ok &= sqjit_native_emit_mov_rcx_mem(&buf, b) && sqjit_native_emit_cmp_rcx_i32(&buf, 0);
            guard(SQ_JIT_JCC_E);
            ok &= sqjit_native_emit_cmp_rcx_i32(&buf, -1);
            guard(SQ_JIT_JCC_E); // includes INT64_MIN / -1
            ok &= sqjit_native_emit_idiv_rcx(&buf);
            if(i.op == _OP_MOD) ok &= sqjit_native_emit_mov_rax_rdx(&buf);
        }
        store(d);
        break;
    }
    case _OP_CMP: case _OP_JCMP: {
        const SQInteger right = i.op == _OP_CMP ? b : d;
        auto left_kind = st[c].kind, right_kind = st[right].kind;
        if(!numeric(left_kind) || !numeric(right_kind)) return false;
        SQJitNativeJcc fail;
        if(left_kind == AK_FLOAT || right_kind == AK_FLOAT) {
            auto lhs = floating(c, left_kind, scratch);
            auto rhs = floating(right, right_kind, scratch+1);
            // A nonzero finite literal cannot form a pair of distinct
            // signed zeroes or identical NaNs. UCOMISD alone then matches
            // ObjCmp, even when the variable operand is a NaN.
            auto ordinary_literal = [&](SQInteger slot) {
                if(!ip || u.analysis.leaders[ip]) return false;
                const auto &prev = u.proto->_instructions[ip-1];
                SQInteger index = -1;
                if(prev.op == _OP_DLOAD && prev._arg2 == slot) index = prev._arg3;
                else if((prev.op == _OP_LOAD || prev.op == _OP_DLOAD) && prev._arg0 == slot) index = prev._arg1;
                if(index < 0 || index >= u.proto->_nliterals) return false;
                const auto &v = u.proto->_literals[index];
                return sq_type(v) == OT_FLOAT && _float(v) != 0.0 && std::isfinite(_float(v));
            };
            const bool identity = left_kind == right_kind && !ordinary_literal(c) && !ordinary_literal(right);
            if(!sqjit_native_emit_float_compare(&buf, (CmpOP)e, lhs, rhs, identity, &fail)) return false;
            if(i.op == _OP_JCMP) {
                const auto target = u.analysis.facts[ip].target;
                const auto live = u.analysis.live_in[target] | u.analysis.live_in[ip+1];
                for(SQInteger n=0; n<scratch+4; ++n)
                    if(n>=scratch || !live.test(n)) sqjit_native_discard_float_slot(&buf,n);
            }
        } else {
            if(!sqjit_native_cmp_false_jcc((CmpOP)e, &fail)) return false;
            load(c);
            SQInteger bound;
            if(sqjit_previous_loads_int_const(u.proto, u.analysis, ip, right, &bound) &&
               sqjit_native_is_int32(bound)) ok &= sqjit_native_emit_cmp_rax_i32(&buf, bound);
            else ok &= sqjit_native_emit_cmp_rax_mem(&buf, right);
        }
        if(i.op == _OP_JCMP) branch(fail);
        else {
            ok &= sqjit_native_emit_setcc_rax(&buf, (fail ^ 1) + 0x10);
            store(d);
        }
        break;
    }
    case _OP_EQ: case _OP_NE: {
        auto lhs = st[c].kind;
        AKind rhs;
        SQInteger right = b;
        if(e) {
            const auto &v = u.proto->_literals[b];
            switch(sq_type(v)) {
            case OT_NULL: rhs = AK_NULL; break;
            case OT_BOOL: rhs = AK_BOOL; break;
            case OT_FLOAT: rhs = AK_FLOAT; break;
            case OT_INTEGER: rhs = AK_INT; break;
            case OT_STRING: rhs = AK_STR_LIT; break;
            default: return false;
            }
            right = scratch+2;
            constant(right, bits(v));
        } else rhs = st[b].kind;
        if(((lhs == AK_MIXED || optional_number(st[c])) && rhs == AK_NULL) ||
           (lhs == AK_NULL && !e && (rhs == AK_MIXED || optional_number(st[b])))) {
            load(kind_slot(lhs == AK_NULL ? right : c));
            ok &= sqjit_native_emit_cmp_rax_i32(&buf, AK_NULL) &&
                sqjit_native_emit_setcc_rax(&buf, i.op == _OP_NE ? 0x95 : 0x94);
            store(d);
            break;
        }
        if(is_text(lhs) && is_text(rhs)) {
            ok &= sqjit_native_emit_mov_rsi_mem(&buf,c) && sqjit_native_emit_mov_rdx_mem(&buf,right);
            helper((const void *)arena_text_equal, false);
            if(i.op == _OP_NE) bytes({0x34,0x01});
            store(d);
            break;
        }
        if((lhs == AK_INT && rhs == AK_NULL) || (rhs == AK_INT && lhs == AK_NULL)) {
            const auto slot = lhs == AK_INT ? c : right;
            if((lhs != AK_INT && e) || !st[slot].nullable) constant(d, i.op == _OP_NE);
            else {
                load(slot);
                ok &= sqjit_native_emit_cmp_rax_i32(&buf,-1) &&
                    sqjit_native_emit_setcc_rax(&buf, i.op == _OP_NE ? 0x95 : 0x94);
                store(d);
            }
            break;
        }
        if(lhs > AK_TBL || rhs > AK_TBL) return false;
        if(numeric(lhs) && numeric(rhs) && (lhs == AK_FLOAT || rhs == AK_FLOAT)) {
            auto l = floating(c, lhs, scratch);
            auto r = floating(right, rhs, scratch+1);
            ok &= sqjit_native_emit_mov_xmm0_local_float(&buf,l) && sqjit_native_emit_ucomi_xmm0_local_float(&buf,r);
            bytes({0x0f,0x9b,0xc1}); // setnp cl
            ok &= sqjit_native_emit_setcc_rax(&buf, 0x94);
            bytes({0x20,0xc8}); // and al,cl
            if(i.op == _OP_NE) bytes({0x34,0x01});
        } else {
            if(lhs != rhs && !(handle(lhs) && rhs == AK_NULL) && !(handle(rhs) && lhs == AK_NULL))
                return false;
            load(c);
            ok &= sqjit_native_emit_cmp_rax_mem(&buf, right) && sqjit_native_emit_setcc_rax(&buf, i.op == _OP_NE ? 0x95 : 0x94);
        }
        store(d);
        break;
    }
    case _OP_NOT:
        truth(b);
        ok &= sqjit_native_emit_setcc_rax(&buf, 0x94);
        store(d);
        break;
    case _OP_JZ: truth(d); branch(SQ_JIT_JCC_E); break;
    case _OP_AND: case _OP_OR:
        truth(c);
        if(d == c || !u.analysis.live_in[ip+1].test(d)) {
            copy(d, c); // MOV preserves the condition flags
            branch(i.op == _OP_AND ? SQ_JIT_JCC_E : SQ_JIT_JCC_NE);
        } else {
            auto skip = jump(i.op == _OP_AND ? SQ_JIT_JCC_NE : SQ_JIT_JCC_E);
            copy(d, c);
            branch(0);
            bind(skip, buf.size);
        }
        break;
    case _OP_POSTFOREACH: break; // Only generators execute this instruction.
    case _OP_FOREACH: {
        if(walking) {
            bytes({0x4d,0x39,0xfe}); // cmp r14,r15
            branch(SQ_JIT_JCC_AE);
            bytes({0x49,0x8b,0x06,0x49,0x83,0xc6,0x08}); // rax = *r14++
            store(c+1);
        } else if(st[d].kind == AK_TBL) {
            artifact->table_orders.emplace_back();
            auto &order = artifact->table_orders.back();
            if(!table_order(u, st[d].mask, order)) return false;
            if(st[d].nullable) { load(d); nonzero(); }
            load(c+2);
            ok &= sqjit_native_emit_cmp_rax_i32(&buf, order.size());
            branch(SQ_JIT_JCC_AE);
            ok &= sqjit_native_emit_mov_rcx_imm64(&buf, (SQInteger)(uintptr_t)order.data());
            bytes({0x48,0x8b,0x14,0xc1,0x48,0xff,0xc0}); // rdx = order[rax]; inc rax
            store(c+2);
            bytes({0x48,0x89,0xd0}); // mov rax,rdx
            store(c);
            if(dense_tables) {
                literal_table(_OP_GET, d, c);
                store(c+1);
            } else {
                ok &= sqjit_native_emit_mov_rsi_mem(&buf,d) && sqjit_native_emit_lea_rcx_mem(&buf,c+1);
                helper(computed_keys ? (const void *)arena_text_table<_OP_GET> : (const void *)arena_tbl_get);
            }
        } else {
            array(d);
            ok &= sqjit_native_emit_mov_rcx_mem(&buf,c+2);
            bytes({0x48,0x3b,0x48,offsetof(SQJitArenaArr,len)});
            branch(SQ_JIT_JCC_AE);
            bytes({0x48,0x8b,0x00,0x48,0x8b,0x04,0xc8}); // data[cursor]
            store(c+1);
            bytes({0x48,0x89,0xc8});
            store(c);
            bytes({0x48,0xff,0xc0});
            store(c+2);
        }
        break;
    }
    case _OP_APPENDARRAY:
        append(st[d], ip, d, c == AAT_STACK ? b : -1, c == AAT_LITERAL ? bits(u.proto->_literals[b]) : (SQInt32)b);
        break;
    case _OP_NEWOBJ:
        if(ip == reusable_array) {
            const auto &a = fixed_arrays.at(1u << u.arr_site_at[ip]);
            bytes({0x49,0xc7,0x85}); word(a.offset + offsetof(SQJitArenaArr,len)); word(0);
            constant(d, fixed_arrays.size());
            break;
        }
        if(i._arg3 == NOT_TABLE && !record_fields.empty()) allocate(-1);
        else helper(i._arg3 == NOT_ARRAY ? (const void *)arena_alloc_arr : (const void *)arena_alloc_tbl);
        store(d);
        break;
    case _OP_INC: case _OP_PINC:
    case _OP_COMPARITH: {
        const SQInteger rhs = b & 0xffff;
        if(i.op != _OP_COMPARITH && !u.analysis.live_in[ip+1].test(d) && fixed_access(u,ip,b,true)) return ok;
        const SQInteger src = i.op == _OP_COMPARITH ? (uint32_t)b >> 16 : b;
        if(st[src].kind == AK_OBJ) {
            auto reg = field_register(st[src].mask,st[c].str_lit);
            if(reg>=0) {
                if(st[src].nullable) { load(src); nonzero(); }
                read_field_reg(reg);
                ok &= sqjit_native_emit_float_op_xmm0_local(&buf,
                    e == '+' ? _OP_ADD : e == '-' ? _OP_SUB : _OP_MUL,rhs);
                write_field_reg(reg);
                if(u.analysis.live_in[ip+1].test(d)) ok &= sqjit_native_emit_mov_local_float_xmm0(&buf,d);
                break;
            }
            if(!field(st[src], st[c].str_lit, src, -1, false, _OP_COMPARITH, true)) return false;
        } else {
            array(src);
            ok &= sqjit_native_emit_mov_rcx_mem(&buf,c);
            bytes({0x48,0x3b,0x48,offsetof(SQJitArenaArr,len)});
            guard(SQ_JIT_JCC_AE);
            bytes({0x48,0x8b,0x00,0x48,0x8d,0x14,0xc8}); // rdx = &data[index]
        }
        if(i.op != _OP_COMPARITH) {
            // DerefInc reads both operands before publishing the result, even
            // when the destination reuses the index or receiver slot.
            const bool live = u.analysis.live_in[ip+1].test(d);
            if(live && i.op == _OP_PINC) bytes({0x48,0x8b,0x02});
            bytes({0x48,0x83,0x02,i._arg3}); // add qword [rdx],sign-extended imm8
            if(live && i.op == _OP_INC) bytes({0x48,0x8b,0x02});
            if(live) store(d);
        } else if(st[rhs].kind == AK_FLOAT) {
            bytes({0xf2,0x0f,0x10,0x02});
            ok &= sqjit_native_emit_float_op_xmm0_local(&buf,
                e == '+' ? _OP_ADD : e == '-' ? _OP_SUB : _OP_MUL, rhs);
            bytes({0xf2,0x0f,0x11,0x02});
            if(u.analysis.live_in[ip+1].test(d)) ok &= sqjit_native_emit_mov_local_float_xmm0(&buf, d);
        } else {
            bytes({0x48,0x8b,0x02});
            if(e == '+') ok &= sqjit_native_emit_add_rax_mem(&buf,rhs);
            else if(e == '-') ok &= sqjit_native_emit_sub_rax_mem(&buf,rhs);
            else ok &= sqjit_native_emit_imul_rax_mem(&buf,rhs);
            bytes({0x48,0x89,0x02});
            store(d);
        }
        break;
    }
    case _OP_GET: case _OP_GETK: case _OP_SET: case _OP_NEWSLOT: case _OP_EXISTS: case _OP_DELETE: {
        bool literal = i.op == _OP_GETK;
        SQInteger src = literal ? c : b;
        const auto &recv = st[src];
        const bool writing = i.op == _OP_SET || i.op == _OP_NEWSLOT;
        const bool fp = writing ? st[e].kind == AK_FLOAT :
            (ip+1 < u.proto->_ninstructions && !u.state[ip+1].empty() && u.state[ip+1][d].kind == AK_FLOAT);
        if(recv.kind == AK_ROOT || recv.kind == AK_BASE) { constant(d, 0); break; } // symbolic function
        if(is_text(recv.kind) || recv.kind == AK_PARTS) {
            if(sizeof(SQChar) != 1 || writing) return false;
            load(src);
            if(literal) ok &= sqjit_native_emit_mov_rcx_imm64(&buf, _integer(u.proto->_literals[b]));
            else ok &= sqjit_native_emit_mov_rcx_mem(&buf, c);
            bytes({0x48,0x3b,0x48,offsetof(ArenaString,length)});
            guard(SQ_JIT_JCC_AE);
            bytes({0x48,0x8b,0x00});
            if(recv.kind == AK_PARTS) {
                static_assert(sizeof(ArenaString) == 16, "string view stride");
                bytes({0x48,0xc1,0xe1,0x04,0x48,0x01,0xc8}); // items + index*16
            } else bytes({0x0f,0xb6,0x04,0x08}); // unsigned byte at bytes[index]
        } else if(recv.kind == AK_OBJ) {
            auto *key = literal ? _string(u.proto->_literals[b]) : st[c].str_lit;
            if(key && !writing && d != src && ip+1 < u.proto->_ninstructions &&
               !u.state[ip+1].empty() && u.state[ip+1][d].kind == AK_ARR &&
               (array_use = indexed_use(u,ip,d)) >= 0) {
                if(receiver != src || array_key != key) {
                    if(!field(recv,key,src,-1,false)) return false;
                    array(-1); // handle already in RAX
                    bytes({0x4c,0x8b,0x48,offsetof(SQJitArenaArr,len),0x4c,0x8b,0x18});
                    array_key = key;
                }
                break;
            }
            if(!field(recv, key, src, writing ? e : -1, fp)) return false;
            if(optional_fields) {
                // R10 still addresses the receiver. The tag belongs to the
                // same slot as the payload and must agree across all classes.
                SQInteger field_id = -1;
                AKind kind = AK_UNSET;
                bool tagged = false;
                for(size_t k = 0; k < classes.size(); ++k) if(recv.mask & (1u << k)) {
                    field_id = classes[k].field_map.at(key);
                    const auto &t = classes[k].field_types[field_id];
                    if(kind != AK_UNSET && (tagged != optional_number(t) ||
                       (kind != t.kind && (kind == AK_FLOAT || t.kind == AK_FLOAT)))) return false;
                    kind = t.kind;
                    tagged = optional_number(t);
                }
                if(tagged) {
                    const SQInteger offset = (max_fields + field_id + 1)*8;
                    if(writing) {
                        if(optional_number(st[e])) load(kind_slot(e));
                        else imm(st[e].kind);
                        bytes({0x49,0x89,0x82}); word(offset);
                        if(d != 255 && optional_number(st[e])) store(kind_slot(d));
                    } else {
                        bytes({0x49,0x8b,0x82}); word(offset);
                        store(kind_slot(d));
                    }
                }
            }
            if(fp) {
                if(!writing) ok &= sqjit_native_emit_mov_local_float_xmm0(&buf,d);
                else if(d != 255) ok &= sqjit_native_emit_copy_float(&buf,d,e);
                break;
            }
        } else if(recv.kind == AK_ARR) {
            const bool cached = array_use == ip;
            array_use = -1;
            if(!cached && fixed_access(u,ip,src,writing)) return ok;
            if(mixed_values) return false;
            if(!cached) array(src);
            SQInteger index;
            if(literal) ok &= sqjit_native_emit_mov_rcx_imm64(&buf, _integer(u.proto->_literals[b]));
            else if(sqjit_previous_loads_int_const(u.proto, u.analysis, ip, c, &index))
                ok &= sqjit_native_emit_mov_rcx_imm64(&buf, index);
            else ok &= sqjit_native_emit_mov_rcx_mem(&buf,c);
            if(cached) bytes({0x4c,0x39,0xc9}); // cmp rcx,r9
            else bytes({0x48,0x3b,0x48,offsetof(SQJitArenaArr,len)});
            guard(SQ_JIT_JCC_AE);
            if(!cached) bytes({0x48,0x8b,0x00}); // mov rax,[rax] (data)
            // [r11+rcx*8] for a cached field, [rax+rcx*8] otherwise.
            const unsigned char address = cached ? 0xcb : 0xc8;
            if(fp) {
                if(writing) ok &= sqjit_native_emit_mov_xmm0_local_float(&buf,e);
                bytes({0xf2});
                if(cached) bytes({0x41});
                bytes({0x0f,(unsigned char)(writing ? 0x11 : 0x10),0x04,address});
                if(!writing) ok &= sqjit_native_emit_mov_local_float_xmm0(&buf,d);
                else if(d != 255) ok &= sqjit_native_emit_copy_float(&buf,d,e);
                break;
            }
            if(writing) ok &= sqjit_native_emit_mov_rdx_mem(&buf,e);
            bytes({(unsigned char)(cached ? 0x49 : 0x48),(unsigned char)(writing ? 0x89 : 0x8b),
                   (unsigned char)(writing ? 0x14 : 0x04),address});
        } else if(recv.kind == AK_TBL && !record_fields.empty()) {
            auto *key = literal ? _string(u.proto->_literals[b]) : st[c].str_lit;
            if(!field(recv, key, src, writing ? e : -1, false, (SQOpcode)i.op)) return false;
        } else if(recv.kind == AK_TBL && literal) {
            if(recv.nullable) { load(src); nonzero(); }
            const auto key = bits(u.proto->_literals[b]);
            if(dense_tables) literal_table(_OP_GET, src, -1, -1, key);
            else {
                ok &= sqjit_native_emit_mov_rsi_mem(&buf,src) && sqjit_native_emit_mov_rdx_i64(&buf,key) &&
                    sqjit_native_emit_lea_rcx_mem(&buf,scratch);
                helper(computed_keys ? (const void *)arena_text_table<_OP_GET> : (const void *)arena_tbl_get);
                load(scratch);
            }
        } else if(recv.kind == AK_TBL && dense_tables && st[c].kind == AK_STR_LIT) {
            if(recv.nullable) { load(src); nonzero(); }
            literal_table((SQOpcode)i.op, src, c, e);
        } else if(recv.kind == AK_TBL) {
            if(recv.nullable) { load(src); nonzero(); }
            ok &= sqjit_native_emit_mov_rsi_mem(&buf,src) && sqjit_native_emit_mov_rdx_mem(&buf,c);
            if(computed_keys && is_text(st[c].kind)) {
                if(i.op == _OP_EXISTS) {
                    ok &= sqjit_native_emit_mov_rcx_imm64(&buf,0);
                    helper((const void *)arena_text_table<_OP_EXISTS>, false);
                } else if(writing) {
                    ok &= sqjit_native_emit_mov_rcx_mem(&buf,e);
                    helper(i.op == _OP_SET ? (const void *)arena_text_table<_OP_SET> :
                                             (const void *)arena_text_table<_OP_NEWSLOT>);
                } else {
                    ok &= sqjit_native_emit_lea_rcx_mem(&buf,scratch);
                    helper(i.op == _OP_GET ? (const void *)arena_text_table<_OP_GET> :
                                             (const void *)arena_text_table<_OP_DELETE>);
                    load(scratch);
                }
            } else if(st[c].kind == AK_VIEW) {
                if(i.op == _OP_EXISTS) {
                    ok &= sqjit_native_emit_mov_rcx_imm64(&buf,0);
                    helper((const void *)arena_text_lookup, false);
                } else if(i.op == _OP_GET) {
                    ok &= sqjit_native_emit_lea_rcx_mem(&buf,scratch);
                    helper((const void *)arena_text_lookup);
                    load(scratch);
                } else return false;
            } else if(i.op == _OP_EXISTS) helper((const void *)arena_tbl_exists, false);
            else if(writing) {
                ok &= sqjit_native_emit_mov_rcx_mem(&buf,e);
                helper(i.op == _OP_SET ? (const void *)arena_tbl_set : (const void *)arena_tbl_newslot);
            } else {
                ok &= sqjit_native_emit_lea_rcx_mem(&buf,scratch);
                helper(i.op == _OP_GET ? (const void *)arena_tbl_get : (const void *)arena_tbl_del);
                load(scratch);
            }
        } else return false;
        if(!writing && fp && buf.cache_floats) {
            bytes({0x66,0x48,0x0f,0x6e,0xc0}); // movq xmm0,rax
            ok &= sqjit_native_emit_mov_local_float_xmm0(&buf,d);
        } else if(!writing) store(d);
        else if(d != 255) copy(d, e);
        break;
    }
    case _OP_PREPCALL: case _OP_PREPCALLK:
        if(st[c].nullable && handle(st[c].kind)) { load(c); nonzero(); }
        if(st[c].kind == AK_TBL) {
            // A slot shadows the default delegate at preparation time.
            SQObjectPtr key = i.op == _OP_PREPCALLK ? u.proto->_literals[b] : SQObjectPtr(st[b].str_lit);
            if(dense_tables) literal_table(_OP_EXISTS, c, -1, -1, bits(key));
            else {
                ok &= sqjit_native_emit_mov_rsi_mem(&buf,c) && sqjit_native_emit_mov_rdx_i64(&buf,bits(key));
                if(computed_keys) {
                    ok &= sqjit_native_emit_mov_rcx_imm64(&buf,0);
                    helper((const void *)arena_text_table<_OP_EXISTS>, false);
                } else helper((const void *)arena_tbl_exists, false);
            }
            ok &= sqjit_native_emit_test_rax_rax(&buf);
            guard(SQ_JIT_JCC_NE);
        }
        if(!u.state[ip+1].empty() && u.state[ip+1][d].kind == AK_PREP_MATH) {
            // The builtin ignores its receiver. Keep the ordinary copy for
            // any other use of the receiver slot, including across branches.
            bool unused=false;
            for(SQInteger next=ip+1; next<u.proto->_ninstructions; ++next) {
                if(u.analysis.leaders[next]) break;
                const auto &op=u.proto->_instructions[next];
                const auto &facts=u.analysis.facts[next];
                if(facts.reads.test(e)) {
                    unused=(op.op==_OP_CALL || op.op==_OP_TAILCALL) && op._arg1==d && op._arg2==e &&
                        (facts.kills.test(e) || !u.analysis.live_in[next+1].test(e));
                    break;
                }
                if(facts.writes.test(e) || facts.writes.test(d)) break;
            }
            if(!unused) copy(e,c);
        } else if(st[c].nullable && (st[c].kind == AK_OBJ || st[c].kind == AK_ARR)) {
            if(e != c) store(e); // nonzero() preserved the checked handle
        } else copy(e, c);
        // The target is part of the plan. Materialize its placeholder only
        // if another instruction can observe the slot as data.
        for(SQInteger n=ip+1; n<u.proto->_ninstructions; ++n) {
            const auto &f = u.analysis.facts[n];
            const auto &use = u.proto->_instructions[n];
            if(u.analysis.leaders[n]) break;
            if(f.reads.test(d)) {
                if((use.op == _OP_CALL || use.op == _OP_TAILCALL) && use._arg1 == d &&
                   (d < use._arg2 || d >= use._arg2+use._arg3) &&
                   (f.kills.test(d) || !f.fallthrough || !u.analysis.live_in[n+1].test(d))) {
                    sqjit_native_discard_float_slot(&buf,d);
                    return ok;
                }
                break;
            }
            if(f.writes.test(d)) break;
        }
        constant(d, 0);
        break;
    case _OP_CALL: return invoke(u, ip);
    case _OP_TAILCALL: case _OP_RETURN:
        if(i.op == _OP_TAILCALL) {
            if(!invoke(u, ip)) return false;
            if(inline_depth && u.ret_type.kind == AK_FLOAT) bytes({0x66,0x48,0x0f,0x6e,0xc0});
        } else if(d == 255) imm(0);
        else if(inline_depth && u.ret_type.kind == AK_FLOAT)
            ok &= sqjit_native_emit_mov_xmm0_local_float(&buf,b);
        else load(b);
        // Return to the caller's continuation with the value in RAX.
        // Guard failures still abandon the entire physical frame.
        if(inline_depth) {
            for(SQInteger next = ip+1; next < u.proto->_ninstructions; ++next) {
                if(u.state[next].empty()) continue;
                branches.push_back({jump(), u.proto->_ninstructions});
                break;
            }
            break;
        }
        if(u.rewind) {
            bytes({0x48,0x89,0xc2}); // mov rdx,rax
            ok &= sqjit_native_emit_mov_rsi_mem(&buf, scratch+3);
            helper((const void *)arena_rewind, false);
        }
        bytes({0x41,0xff,0xc4}); // inc r12d
        finish(false);
        break;
    default: return false;
    }
    return ok;
}

// A leaf loop may reuse a field address already checked in its preheader.
// Only accept one entry and one backedge. No object store (even through an
// alias), array growth, helper, or receiver change may invalidate the cache.
SQInteger X64Arena::invariant_body(const ArenaUnit &u, SQInteger start) const
{
    // Only pin_slots' call-free inline subset has a register map.
    if(receiver < 0 || !array_key || buf.integer_registers.empty() ||
       u.analysis.loop_written[start].test(receiver)) return -1;
    auto *p = u.proto;
    const SQInteger test = start + (p->_instructions[start].op == _OP_LOADINT);
    if(test >= p->_ninstructions || p->_instructions[test].op != _OP_JCMP) return -1;
    const SQInteger end = u.analysis.facts[test].target;
    if(end <= test+1 || p->_instructions[end-1].op != _OP_JMP ||
       u.analysis.facts[end-1].target != start) return -1;
    for(SQInteger ip=0; ip<p->_ninstructions; ++ip) {
        const auto &i = p->_instructions[ip];
        const SQInteger target = u.analysis.facts[ip].target;
        if(ip != end-1 && target >= start && target < end) return -1;
        if(ip <= test || ip >= end-1) continue;
        if(target >= 0 || u.state[ip].empty() || !u.analysis.facts[ip].fallthrough) return -1;
        if(i.op == _OP_COMPARITH) return -1;
        if(i.op != _OP_GETK && i.op != _OP_GET && i.op != _OP_SET) continue;
        const auto src = i.op == _OP_GETK ? i._arg2 : i._arg1;
        if(u.state[ip][src].kind != AK_OBJ) continue;
        if(src != receiver || i.op != _OP_GETK) return -1;
        if(u.state[ip+1].empty() ||
           (u.state[ip+1][i._arg0].kind == AK_ARR && _string(p->_literals[i._arg1]) != array_key))
            return -1;
    }
    return test+1;
}

void X64Arena::callees(const AType &fn, std::vector<SQInteger> &pending) const
{
    switch(fn.kind) {
    case AK_PREP_CTOR:
        if(classes[fn.ref_id].ctor_unit >= 0) pending.push_back(classes[fn.ref_id].ctor_unit);
        break;
    case AK_PREP_METHOD:
        for(size_t k = 0; k < classes.size(); ++k)
            if(fn.mask & (1u << k)) pending.push_back(classes[k].method_unit.at(fn.str_lit));
        break;
    case AK_PREP_BASE: case AK_PREP_FREE: pending.push_back(fn.ref_id); break;
    default: break;
    }
}

// Walk a stable array by address when only the value is observed. Require
// one entrance and one exit to balance the two saved caller registers.
// Guard failures unwind the entire physical frame, including its saved pins.
SQInteger X64Arena::array_walk(const ArenaUnit &u) const
{
    if(!inline_depth || !saved_pins || buf.pinned_slots[0] >= 0) return -1;
    auto *p = u.proto;
    const auto &a = u.analysis;
    SQInteger head = 1;
    while(head < p->_ninstructions && p->_instructions[head].op != _OP_FOREACH) ++head;
    if(head == p->_ninstructions || u.state[head].empty()) return -1;
    const auto &loop = p->_instructions[head];
    const auto &init = p->_instructions[head-1];
    const auto end = a.facts[head].target;
    const auto key = loop._arg2;
    if(u.state[head][loop._arg0].kind != AK_ARR || end <= head+2 || end >= p->_ninstructions ||
       init.op != _OP_LOADNULLS || init._arg0 != key || init._arg1 != 3 ||
       p->_instructions[head+1].op != _OP_POSTFOREACH || a.facts[head+1].target != end ||
       p->_instructions[end-1].op != _OP_JMP || a.facts[end-1].target != head ||
       a.live_in[head+1].test(key) || a.live_in[end].test(key) || a.live_in[end].test(key+2))
        return -1;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        if(ip == head || ip == head+1 || ip == end-1) continue;
        const auto &f = a.facts[ip];
        if(f.target >= head && f.target <= end) return -1;
        if(ip > head && ip < end && (!f.fallthrough || f.target >= 0 ||
           f.writes.test(loop._arg0) || f.reads.test(key+2) || f.writes.test(key+2))) return -1;
    }
    // Even allocating a different array can relocate inline storage.
    // Visit every possible method target, including operations via aliases.
    std::vector<SQInteger> pending;
    std::vector<bool> seen(units.size());
    auto stable = [&](const ArenaUnit &unit, SQInteger first, SQInteger last) {
        if(unit.rewind) return false;
        for(SQInteger ip=first; ip<last; ++ip) {
            if(unit.state[ip].empty()) continue;
            const auto &i = unit.proto->_instructions[ip];
            if(i.op == _OP_APPENDARRAY || (i.op == _OP_NEWOBJ && i._arg3 == NOT_ARRAY)) return false;
            if(i.op != _OP_CALL && i.op != _OP_TAILCALL) continue;
            const auto &fn = unit.state[ip][i._arg1];
            if(fn.kind == AK_PREP_ARRAY_CTOR || (fn.kind == AK_PREP_ARR && fn.ref_id != 1)) return false;
            callees(fn,pending);
        }
        return true;
    };
    if(!stable(u,head+2,end-1)) return -1;
    while(!pending.empty()) {
        const auto id = pending.back();
        pending.pop_back();
        if(seen[id]) continue;
        seen[id] = true;
        if(!stable(units[id],0,units[id].proto->_ninstructions)) return -1;
    }
    return head;
}

// Examine the loop's transitive callees, excluding setup-only constructors.
// A store through any alias counts as publication, even when the destination
// may itself be local. This makes the cheap rewind deliberately conservative.
void X64Arena::plan_lifetimes()
{
    if(classes.empty() || (!tbl_val_types.empty() && record_fields.empty())) return;
    const auto &root = units[0];
    SQInteger head = -1;
    for(SQInteger ip = 0; ip < root.proto->_ninstructions; ++ip) {
        auto edge = root.analysis.facts[ip].target;
        if(edge >= 0 && edge <= ip) {
            if(head >= 0) return;
            head = edge;
        }
    }
    if(head < 0 || root.state[head].empty() || !root.analysis.leaders[head]) return;
    // Save a rewind mark only on the unique fallthrough from the prefix.
    for(SQInteger ip = 0; ip < head; ++ip)
        if(root.analysis.facts[ip].target >= 0 || !root.analysis.facts[ip].fallthrough) return;
    bool creates = false, escapes = false;
    std::vector<bool> seen(units.size());
    std::vector<SQInteger> pending(1,0);
    while(!pending.empty()) {
        auto id = pending.back();
        pending.pop_back();
        if(seen[id]) continue;
        seen[id] = true;
        auto &u = units[id];
        for(SQInteger ip = id ? 0 : head; ip < u.proto->_ninstructions; ++ip) {
            auto &st = u.state[ip];
            if(st.empty()) continue;
            const auto &i = u.proto->_instructions[ip];
            if(i.op == _OP_NEWOBJ && i._arg3 == NOT_TABLE) creates = true;
            if(i.op == _OP_SET || i.op == _OP_NEWSLOT) escapes |= handle(st[i._arg3].kind);
            if(i.op == _OP_APPENDARRAY && i._arg2 == AAT_STACK) escapes |= handle(st[i._arg1].kind);
            if(i.op != _OP_CALL && i.op != _OP_TAILCALL) continue;
            const auto &fn = st[i._arg1];
            if(fn.kind == AK_PREP_CTOR) creates = true;
            if(fn.kind == AK_PREP_ARRAY_CTOR || fn.kind == AK_PREP_ARR) escapes = true;
            callees(fn,pending);
        }
    }
    if(!creates) return;
    auto &layout = artifact->survivors;
    for(SQInteger r = 0; r < root.proto->_stacksize; ++r) {
        if(!root.analysis.live_in[head].test(r)) continue;
        auto kind = root.state[head][r].kind;
        if(kind == AK_TBL || kind == AK_CONFLICT || kind == AK_UNSET) return;
        if(kind == AK_OBJ) {
            layout.roots.push_back(r);
            if(root.analysis.loop_written[head].test(r)) escapes = true;
        }
    }
    if(!escapes) {
        rewind_header = head;
        return;
    }
    // Arrays have no runtime element tag. Require a uniform representation
    // if any contains an instance. Records may die in the loop but must not
    // be reachable at this boundary, where their bitmap is not a class id.
    for(auto &t : arr_elem_types) {
        if(t.kind == AK_TBL) return;
        if(t.kind == AK_OBJ) layout.object_arrays = true;
    }
    if(layout.object_arrays)
        for(auto &t : arr_elem_types) if(t.kind != AK_OBJ) return;
    for(auto &c : classes) {
        layout.fields.emplace_back();
        for(unsigned n = 0; n < c.field_types.size(); ++n) {
            auto kind = c.field_types[n].kind;
            if(kind == AK_TBL) return;
            if(kind == AK_OBJ) layout.fields.back().push_back(n+1);
        }
    }
    compact_header = head;
}

void X64Arena::compact_objects()
{
    receiver = -1;
    bytes({0x49,0x8b,0x45,offsetof(SQJitObjArena,obj_len)});
    bytes({0x49,0x3b,0x85}); word(offsetof(ArenaExecution,next_compaction));
    SQJitX64FloatSnapshot snapshot(buf);
    bytes({0x0f,SQ_JIT_JCC_B});
    const auto skip = buf.size;
    word(0);
    const auto &layout = artifact->survivors;
    for(auto r : layout.roots) if(sqjit_native_pinned_slot_reg(&buf,r) >= 0) {
        load(r);
        ok &= sqjit_native_emit_mov_local_mem_rax(&buf,r);
    }
    ok &= sqjit_native_emit_lea_rsi_mem(&buf,0) &&
        sqjit_native_emit_mov_rdx_i64(&buf,(SQInteger)(uintptr_t)&layout);
    helper((const void *)ArenaSurvivors::compact, false);
    ok &= snapshot.Restore(buf,true);
    for(auto r : layout.roots) ok &= sqjit_native_sync_pinned_slot_from_local(&buf,r);
    bind(skip,buf.size);
}

// Fused branches need a single entry and dead definitions on both exits.
bool X64Arena::dead_test_outputs(const ArenaUnit &u, SQInteger ip, SQInteger test)
{
    SQSlotSet writes;
    for(SQInteger n=ip; n<=test; ++n) {
        if((n != ip && u.analysis.leaders[n]) || u.promotions.count(n)) return false;
        writes |= u.analysis.facts[n].writes;
    }
    const auto target = u.analysis.facts[test].target;
    if(target < 0 || (writes & (u.analysis.live_in[test+1] | u.analysis.live_in[target])).any()) return false;
    return true;
}

// A temporary optional value compared only to null needs no payload load.
// Compare the tag in place. A valid zero, including -0.0, is still present.
SQInteger X64Arena::null_test(const ArenaUnit &u, SQInteger ip, SQJitX64FloatLoops &loops)
{
    const auto *p = u.proto;
    const SQInteger test = ip+3;
    if(!optional_fields || test >= p->_ninstructions) return -1;
    const auto *code = p->_instructions + ip;
    const auto &get = code[0], &nil = code[1], &cmp = code[2], &jz = code[3];
    if(get.op != _OP_GETK || nil.op != _OP_LOADNULLS || nil._arg1 != 1 || nil._arg0 == get._arg0 ||
       (cmp.op != _OP_EQ && cmp.op != _OP_NE) || cmp._arg3 ||
       cmp._arg2 != get._arg0 || cmp._arg1 != nil._arg0 ||
       jz.op != _OP_JZ || jz._arg0 != cmp._arg0 || !dead_test_outputs(u,ip,test)) return -1;
    const auto &obj = u.state[ip][get._arg2];
    if(obj.kind != AK_OBJ || !obj.mask || (obj.mask & (obj.mask-1)) ||
       !optional_number(u.state[ip+1][get._arg0])) return -1;
    auto *key = _string(p->_literals[get._arg1]);
    if(!field(obj,key,get._arg2,-1,false,_OP_GETK,true)) { ok = false; return -1; }
    bytes({0x48,0x83,0xba}); word(max_fields*8); bytes({AK_NULL});
    SQInteger patch = -1;
    ok &= loops.Condition(test,buf,cmp.op == _OP_EQ ? SQ_JIT_JCC_NE : SQ_JIT_JCC_E,&patch);
    branches.push_back({patch,u.analysis.facts[test].target});
    return test;
}

// Fuse a temporary integer mask and a zero test into TEST/Jcc. Require
// one entry and prove that neither successor reads a skipped definition.
SQInteger X64Arena::mask_test(const ArenaUnit &u, SQInteger ip, SQJitX64FloatLoops &loops)
{
    const auto *p = u.proto;
    const auto *code = p->_instructions;
    if(ip+2 >= p->_ninstructions || code[ip].op != _OP_LOADINT ||
       code[ip+1].op != _OP_BITW || code[ip+1]._arg3 != BW_AND ||
       code[ip+1]._arg1 != code[ip]._arg0 || code[ip+1]._arg2 == code[ip]._arg0) return -1;
    const auto src = code[ip+1]._arg2, value = code[ip+1]._arg0;
    if(u.state[ip][src].kind != AK_INT || u.state[ip][src].nullable) return -1;
    SQInteger test = ip+2;
    SQInteger condition = value;
    auto cc = SQ_JIT_JCC_E;
    if(code[test].op == _OP_LOADINT && code[test]._arg1 == 0 && test+2 < p->_ninstructions) {
        auto zero = code[test]._arg0;
        const auto &cmp = code[test+1];
        if(value == zero || (cmp.op != _OP_EQ && cmp.op != _OP_NE) || cmp._arg3 ||
           !((cmp._arg1 == zero && cmp._arg2 == value) || (cmp._arg1 == value && cmp._arg2 == zero))) return -1;
        condition = cmp._arg0;
        if(cmp.op == _OP_EQ) cc = SQ_JIT_JCC_NE;
        test += 2;
    }
    if(code[test].op != _OP_JZ || code[test]._arg0 != condition) return -1;
    if(!dead_test_outputs(u,ip,test)) return -1;
    const auto target = u.analysis.facts[test].target;
    load(src);
    bytes({0x48,0xa9}); word(sqjit_loadint_value(code[ip]));
    SQInteger patch = -1;
    ok &= loops.Condition(test,buf,cc,&patch);
    branches.push_back({patch,target});
    return test;
}

// One checkpoint per invocation. Choose the last loop, with no backedge
// into the setup code. A borrowed value live on entry must be invariant,
// and no operation in the loop may retain a new view in a container.
SQInteger X64Arena::text_checkpoint(const ArenaUnit &unit) const
{
    if(!text_storage || units.size() != 1 || !classes.empty() || mixed_values) return -1;
    const auto &a = unit.analysis;
    auto *p = unit.proto;
    SQInteger end = p->_ninstructions-1;
    while(end >= 0 && (a.facts[end].target < 0 || a.facts[end].target >= end)) --end;
    if(end < 0 || p->_instructions[end].op != _OP_JMP) return -1;
    const auto head = a.facts[end].target;
    if(unit.state[head].empty()) return -1;
    for(SQInteger r = 0; r < p->_stacksize; ++r) {
        if(!a.live_in[head].test(r)) continue;
        const auto kind = unit.state[head][r].kind;
        if(kind == AK_UNSET || kind == AK_CONFLICT) return -1;
        if((kind == AK_VIEW || kind == AK_PARTS) && a.loop_written[head].test(r)) return -1;
    }
    for(SQInteger ip = 0; ip <= end; ++ip) {
        const auto &f = a.facts[ip];
        if(ip < head) {
            if(f.target > head && f.target <= end) return -1;
            continue;
        }
        if(f.target >= 0 && f.target < head) return -1;
        if(!(f.effects & SQ_BC_MUTATE) || unit.state[ip].empty()) continue;
        const auto &i = p->_instructions[ip];
        if(i.op == _OP_CALL || i.op == _OP_TAILCALL) {
            auto fn = unit.state[ip][i._arg1].kind;
            if(fn != AK_PREP_TEXT && fn != AK_PREP_STRING_LEN && fn != AK_PREP_TABLE_LEN) return -1;
        } else if(i.op == _OP_SET || i.op == _OP_NEWSLOT) {
            // Inserted keys have separate storage. Values do not.
            auto val = unit.state[ip][i._arg3].kind;
            if(val < AK_NULL || val > AK_BOOL) return -1;
        } else if(i.op != _OP_DELETE) return -1;
    }
    return head;
}

bool X64Arena::body(ArenaUnit &unit, const std::vector<SQInteger> *reset_text)
{
    unit.emitting = true;
    const auto first = branches.size();
    auto *up = unit.proto;
    std::vector<SQInteger> offsets(up->_ninstructions + 1, -1);
    SQInteger retained_body = -1;
    receiver = -1;
    // Reset helpers at a loop header clobber loop-carried XMM registers.
    const bool resets = reset_text && std::any_of(reset_text->begin(),reset_text->end(),
        [](SQInteger mark) { return mark >= 0; });
    const auto checkpoint = resets ? -1 : text_checkpoint(unit);
    SQJitX64FloatLoops loops(up, unit.analysis, 0, up->_ninstructions-1,
                            buf.cache_floats && !resets && checkpoint < 0,true);
    const auto walk = array_walk(unit);
    const auto walk_end = walk >= 0 ? unit.analysis.facts[walk].target : -1;
    const bool shared_entry = inline_depth && std::none_of(unit.analysis.facts.begin(),unit.analysis.facts.end(),
        [](const SQBytecodeFacts &f) { return f.target >= 0; });
    std::vector<SQJitSlotState> slots(buf.cache_floats ? up->_stacksize : 0);
    for(SQInteger ip = 0; ip < up->_ninstructions; ++ip) {
        if(unit.state[ip].empty()) continue;
        // Taken edges already spill before branching. The fallthrough
        // spill must precede the label so incoming jumps skip it.
        if(unit.analysis.leaders[ip] && ip != retained_body) {
            retained_body = invariant_body(unit, ip);
            if(retained_body < 0) receiver = -1;
        }
        // Allocate once on fallthrough. Backedges skip this helper.
        if(reusable_array >= 0 && ip == fixed_start) helper((const void *)arena_alloc_arr);
        if(buf.cache_floats && unit.analysis.leaders[ip] && !(ip == 0 && shared_entry)) {
            for(SQInteger n=0; n<up->_stacksize; ++n)
                slots[n].kind = unit.state[ip][n].kind == AK_FLOAT ? SQ_JIT_SLOT_FLOAT : SQ_JIT_SLOT_UNKNOWN;
            if(!loops.Enter(ip, buf, slots.data())) return false;
        }
        // Inlined frames occupy at most 128 slots plus four scratch words.
        // Keep the mark beyond them, including across nested helper calls.
        constexpr SQInteger mark = mark_slot;
        if(unit.kind == U_ROOT && ip == rewind_header) {
            frame_slots = std::max(frame_slots, mark+1);
            bytes({0x49,0x8b,0x45,offsetof(SQJitObjArena,obj_len)});
            store(mark);
        }
        if(ip == walk) {
            array(up->_instructions[ip]._arg0);
            ok &= sqjit_native_emit_push_r14(&buf) && sqjit_native_emit_push_r15(&buf);
            bytes({0x4c,0x8b,0x30,0x4c,0x8b,0x78,offsetof(SQJitArenaArr,len)});
            bytes({0x4f,0x8d,0x3c,0xfe}); // end = data + len*8
        }
        offsets[ip] = buf.size;
        if(unit.analysis.leaders[ip] && !(ip == 0 && shared_entry)) rax_end = -1;
        if(ip == walk_end)
            ok &= sqjit_native_emit_pop_r15(&buf) && sqjit_native_emit_pop_r14(&buf);
        if(unit.kind == U_ROOT && ip == rewind_header) {
            load(mark);
            bytes({0x49,0x89,0x45,offsetof(SQJitObjArena,obj_len)});
        }
        if(unit.kind == U_ROOT && ip == compact_header) compact_objects();
        if(ip == checkpoint) helper((const void *)arena_text_iteration, false);
        else if(reset_text && (*reset_text)[ip] > 0) {
            ok &= sqjit_native_emit_mov_rsi_i64(&buf, (*reset_text)[ip]);
            helper((const void *)arena_reset_iteration, false);
        } else if(reset_text && (*reset_text)[ip] == 0) helper((const void *)arena_text_reset, false);
        const auto op = up->_instructions[ip].op;
        if(op == _OP_LOADINT || (optional_fields && op == _OP_GETK)) {
            const auto fused = op == _OP_LOADINT ? mask_test(unit,ip,loops) : null_test(unit,ip,loops);
            if(!ok) return false;
            if(fused >= 0) {
                receiver = -1;
                ip = fused;
                continue;
            }
        }
        auto promote = [&]() {
            auto pos = unit.promotions.find(ip);
            if(pos != unit.promotions.end())
                for(const auto &def : pos->second) constant(kind_slot(def.first),def.second);
        };
        // Branches preserve the promoted operands. A plain fallthrough
        // can define a new value in a slot whose old tag is still needed.
        const bool branch = unit.analysis.facts[ip].target >= 0;
        if((mixed_values || optional_fields) && branch) promote();
        if(!emit(unit, ip, loops, ip == walk) || !ok) return false;
        if((mixed_values || optional_fields) && !branch) promote();
        if(receiver >= 0) {
            const auto &i = up->_instructions[ip];
            bool clobbers = i.op == _OP_CALL || i.op == _OP_TAILCALL;
            if(clobbers) {
                const auto &fn = unit.state[ip][i._arg1];
                if(fn.kind == AK_PREP_MATH &&
                   (fn.ref_id == SQ_NATIVE_MATH_SQRT || fn.ref_id == SQ_NATIVE_MATH_FABS)) clobbers = false;
            }
            if(clobbers || unit.analysis.facts[ip].writes.test(receiver)) receiver = -1;
        }
        if(buf.cache_floats) {
            // A copy can leave several slot names in the same register.
            // Drop every dead name before reusing an inlined frame.
            for(SQInteger slot=0; slot<scratch+4; ++slot) {
                if(slot >= scratch || ip+1 == up->_ninstructions ||
                   up->_instructions[ip].op == _OP_TAILCALL ||
                   !unit.analysis.facts[ip].fallthrough || !unit.analysis.live_in[ip+1].test(slot))
                    sqjit_native_discard_float_slot(&buf,slot);
            }
        }
    }
    rax_end = -1;
    offsets[up->_ninstructions] = buf.size;
    for(size_t n = first; n < branches.size(); ++n) {
        const auto &r = branches[n];
        bind(r.patch_offset, offsets[r.target_ip]);
    }
    branches.resize(first);
    unit.emitting = false;
    return ok;
}

bool X64Arena::build(SQFunctionProto *p, SQObjectPtr *entry, SQClosure *closure,
                     SQJitNative *native, SQJitCompileAttempt &attempt)
{
    if(!Analyze(p, entry, closure, native, attempt)) return false;
    artifact.reset(new ArenaArtifact);
    plan_lifetimes();
    find_initializers();
    find_register_fields();
    if(!tbl_val_types.empty()) {
        size_t strings = 0;
        for(const auto &u : units)
            for(SQInteger n = 0; n < u.proto->_nliterals; ++n)
                if(sq_type(u.proto->_literals[n]) == OT_STRING) ++strings;
        dense_tables = !computed_keys && strings <= sizeof(SQJitArenaIntTbl::inline_states);
    }
    artifact->text_methods = text_methods;
    artifact->split_key = split_key;
    if(text_methods && !artifact->text_matches(p->_sharedstate, entry[0])) return false;
    // Only rewind at a root loop header when no live value can refer to
    // scratch. Mutable containers and other frames may retain aliases.
    auto borrowed = [](const AType &t) { return t.kind == AK_VIEW || t.kind == AK_PARTS; };
    const bool local_text = text_storage && units.size() == 1 && classes.empty() &&
        std::none_of(arr_elem_types.begin(), arr_elem_types.end(), borrowed) &&
        std::none_of(tbl_val_types.begin(), tbl_val_types.end(), borrowed);
    // If arrays cannot be stored in the graph or returned, every local
    // allocation dies with its creating frame. Reuse that suffix on return.
    bool local_arrays = classes.empty();
    for(const auto &type : arr_elem_types) if(type.kind == AK_ARR) local_arrays = false;
    for(const auto &type : tbl_val_types) if(type.kind == AK_ARR) local_arrays = false;
    for(const auto &u : units) if(u.ret_type.kind == AK_ARR) local_arrays = false;
    // Supply the fourth host argument while preserving the VM entry ABI.
#if SQJIT_ABI_WIN64
    bytes({0x49,0xb9}); // r9
#else
    bytes({0x48,0xb9}); // rcx
#endif
    ok &= sqjit_native_emit_i64(&buf, (SQInteger)(uintptr_t)artifact.get()) &&
        sqjit_native_emit_mov_rax_ptr(&buf, (const void *)ArenaArtifact::run);
    bytes({0xff,0xe0}); // jmp rax
    bridge(0);
    buf.cache_floats = uses_float;
    for(auto &unit : units)
        unit.rewind = local_arrays && unit.kind != U_ROOT &&
            std::any_of(unit.arr_site_at.begin(), unit.arr_site_at.end(), [](SQInteger site){ return site >= 0; });
    // Only emit standalone bodies that still have a caller after inlining.
    for(size_t n = 0; n < calls.size(); ++n) {
        auto &unit = units[calls[n].target_ip];
        if(unit.entry >= 0) continue;
        branches.clear();
        failures.clear();
        unit.entry = buf.size;
        auto *up = unit.proto;
        scratch = up->_stacksize;
        frame_slots = optional_fields ? kind_slot(scratch) : scratch + 4 + (mixed_values ? scratch : 0);
        pin_slots(unit);
        saved_pins = buf.pinned_slots[0] >= 0;
        // Four pushes preserve call alignment and leave the RBP-relative
        // argument layout unchanged. Every private return restores them.
        if(buf.pinned_slots[0] >= 0)
            ok &= sqjit_native_emit_push_r14(&buf) && sqjit_native_emit_push_r15(&buf) &&
                sqjit_native_emit_push_rbx(&buf) && sqjit_native_emit_push_r13(&buf);
        ok &= sqjit_native_emit_push_rbp(&buf) && sqjit_native_emit_mov_rbp_rsp(&buf);
        // One sub rsp,imm32 on both ABIs. Even the largest inlined frame
        // (260 words including mixed tags) fits within a single Win64 stack probe.
        const auto frame_size = buf.size + 3;
        ok &= sqjit_native_emit_alloc_frame(&buf, (frame_slots*8 + 15) & ~15);
        bytes({0x41,0xff,0xcc}); // dec r12d
        guard(SQ_JIT_JCC_E);
        store(0);
        if(unit.rewind) {
            bytes({0x49,0x8b,0x45,offsetof(SQJitObjArena,arr_len)});
            store(scratch+3);
        }
        for(SQInteger n = 1; n < up->_nparameters; ++n) {
            bytes({0x48,0x8b,0x82}); word(-8*n); // mov rax,[rdx-n*8]
            store(n);
            if(mixed_values && unit.state[0][n].kind == AK_MIXED) constant(kind_slot(n),root_args[n].kind);
        }
        // -1 keeps all scratch, 0 resets just text, a positive mark also
        // drops arrays created after the straight-line setup. Without nested
        // arrays, tables or other units, only live locals can retain them.
        std::vector<SQInteger> reset_text(up->_ninstructions, -1);
        const bool temporary_arrays = local_arrays && units.size() == 1 &&
            tbl_val_types.empty() && !arr_elem_types.empty();
        if(local_text || temporary_arrays) for(SQInteger ip = 0; ip < up->_ninstructions; ++ip) {
            auto target = unit.analysis.facts[ip].target;
            if(target < 0 || target >= ip || unit.state[target].empty()) continue;
            bool safe = true;
            uint32_t live_arrays = 0;
            for(SQInteger r = 0; r < up->_stacksize; ++r) {
                if(!unit.analysis.live_in[target].test(r)) continue;
                const auto &t = unit.state[target][r];
                if(borrowed(t) || t.kind == AK_UNSET || t.kind == AK_CONFLICT) safe = false;
                if(t.kind == AK_ARR) live_arrays |= t.mask;
            }
            if(!safe) continue;
            if(local_text) reset_text[target] = 0;
            if(!temporary_arrays) continue;
            SQInteger mark = 1; // slot zero represents null
            for(SQInteger at = 0; at < up->_ninstructions; ++at) {
                const auto edge = unit.analysis.facts[at].target;
                if(edge >= 0 && (at < target || edge < target)) { safe = false; break; }
                if(at >= target) continue;
                const auto site = unit.arr_site_at[at];
                if(site < 0) continue;
                if(borrowed(arr_elem_types[site])) { safe = false; break; }
                live_arrays &= ~(1u << site);
                ++mark;
            }
            if(safe && !live_arrays && mark <= (SQInteger)arr_elem_types.size())
                reset_text[target] = mark;
        }
        if(!find_fixed_arrays(reset_text)) fixed_arrays.clear();
        if(!body(unit, &reset_text)) return false;
        if(!sqjit_native_patch_i32(&buf, frame_size, (frame_slots*8 + 15) & ~15)) return false;
        for(auto pos : failures) bind(pos, buf.size);
        finish(true);
        if(!ok) return false;
        for(auto &r : bridges) {
            if(units[r.target_ip].bridge < 0) bridge(r.target_ip);
            bind(r.patch_offset, units[r.target_ip].bridge);
        }
        bridges.clear();
    }
    for(auto &r : calls) bind(r.patch_offset, units[r.target_ip].entry);
    if(dense_tables && artifact->strings.size() > sizeof(SQJitArenaIntTbl::inline_states)) return false;
    if(!doubles.empty()) {
        for(SQInteger n = (8 - (buf.size & 7)) & 7; n > 0; --n) bytes({0xcc});
        std::vector<SQInteger> pool(doubles.size());
        for(const auto &v : doubles) pool[v.second] = v.first;
        for(const auto &ref : double_refs) bind(ref.patch_offset,buf.size + ref.target_ip*8);
        for(auto raw : pool) ok &= sqjit_native_emit_i64(&buf,raw);
    }
    if(!ok || !artifact->mapping.Install(buf.Bytes(), buf.size)) return false;

    auto *code = (unsigned char *)artifact->mapping.Entry();
    artifact->root = (ArenaBody)(code + units[0].bridge);
    artifact->stride = object_stride();
    artifact->delegates = arr_del_flags;
    artifact->result = tag(root_ret);
    artifact->floating = uses_float;
    artifact->string_length = string_length;
    artifact->table_length = table_length;
    artifact->array_constructor = array_constructor;
    // A private loop can precede the first guaranteed overwrite. Follow
    // both successors until every path either replaces the temporary or
    // reaches a return. An empty foreach must take the exit edge here too.
    artifact->writes_temp = true;
    std::vector<bool> seen(p->_ninstructions);
    std::vector<SQInteger> pending(1, 0);
    while(!pending.empty()) {
        SQInteger ip = pending.back();
        pending.pop_back();
        if(ip < 0 || ip >= p->_ninstructions || units[0].state[ip].empty()) return false;
        if(seen[ip]) continue;
        seen[ip] = true;
        const auto &i = p->_instructions[ip];
        if(i.op == _OP_PREPCALL || i.op == _OP_JCMP ||
           (i.op == _OP_PREPCALLK && units[0].state[ip][i._arg2].kind != AK_ARR)) continue;
        const auto &facts = units[0].analysis.facts[ip];
        if(i.op == _OP_TAILCALL || (!facts.fallthrough && facts.target < 0)) {
            artifact->writes_temp = false;
            break;
        }
        if(facts.target >= 0) pending.push_back(facts.target);
        if(facts.fallthrough) pending.push_back(ip+1);
    }
    for(SQInteger n = 1; n < p->_nparameters; ++n) artifact->parameters[n] = tag(root_args[n].kind);
    for(auto &ci : classes) artifact->classes.push_back(std::move(ci.binding));
    for(auto &it : base_bindings) artifact->classes.push_back(std::move(it.second));
    artifact->functions = std::move(func_bindings);
    artifact->numbers = std::move(num_bindings);
    native->_code.SetExternal(code, artifact.release(), ArenaArtifact::release);
    native->_stack_live_slots = native->_stack_storage_slots = p->_nparameters;
    return true;
}
} // namespace
