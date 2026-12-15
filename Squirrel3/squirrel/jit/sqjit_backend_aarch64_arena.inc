// Only scalars cross this native entry. Arrays and objects are local to the invocation.
// No operation in a compiled body can call the VM or mutate a user object,
// so on failure it is safe to discard all scratch and replay from the start.
#include "sqjit_scalar_inline.h"
#include "sqjit_specialize.h"
#include "../sqstringsplit.h"
#include "sqjit_leaf.h"
#include "sqjit_numeric_ops.h"
#include "sqjit_object_inline.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <new>
#include <string>

extern bool sq_nativeclosure_is_base_array(SQNativeClosure *);
extern bool sq_nativeclosure_is_array_append(SQNativeClosure *);
extern bool sq_nativeclosure_is_array_pop(SQNativeClosure *);
extern bool sq_nativeclosure_is_array_sort(SQNativeClosure *);
extern bool sq_nativeclosure_is_array_join(SQNativeClosure *);
extern bool sq_nativeclosure_is_default_tostring(SQNativeClosure *);
extern bool sq_nativeclosure_is_string_find(SQNativeClosure *);
extern bool sq_nativeclosure_is_string_split(SQNativeClosure *);
extern bool sq_nativeclosure_is_string_slice(SQNativeClosure *);
extern bool sq_nativeclosure_is_string_tolower(SQNativeClosure *);
extern bool sq_nativeclosure_is_string_toupper(SQNativeClosure *);
extern SQFUNCTION sq_std_string_split_fn();

#include "sqjit_array_reduce.inc"

namespace {
#include "sqjit_arena_runtime.inc"
#include "sqjit_arena_plan.inc"
#include "sqjit_arena_strings.inc"

using A64Literals = std::map<std::basic_string<SQChar>, ArenaString>;

struct A64ArenaStorage {
    // X19 is also the argument to the shared string helpers.
    ArenaExecution text;
    // References in registers and fields must survive every allocation.
    // Bump through the inline words first and retain overflow blocks until
    // the whole invocation finishes, including on a failed guard.
    struct Block { Block *previous; SQInteger words[4096]; };
    SQInteger *next, *limit, *mark;
    Block *blocks = nullptr;

    SQJitArenaArr *reuse[32];

    // Unlike a table handle, an array reference is a descriptor address.
    // Grow in pages so earlier references stay valid, including aliases in
    // fields, tables and nested arrays. Charge all pages to the arena.
    enum { PageSize = 64 };
    struct Page { Page *previous; int len; SQJitArenaArr entries[PageSize]; };
    Page *pages = nullptr;
    SQInteger extraArrays = 0;
    SQInteger tableValue;

    // Resolve the default method only if the receiver has no own "len".
    template<bool byContent>
    static SQInteger prepareLength(A64ArenaStorage *s, SQInteger id, SQInteger key) {
        if(id <= 0 || id >= s->text.storage.tbl_len) return 0;
        if(byContent) return !arena_text_table<_OP_EXISTS>(&s->text, id, (const ArenaString *)(uintptr_t)key, 0);
        return !arena_tbl_exists(&s->text.storage, id, key);
    }
    static SQInteger makeTable(A64ArenaStorage *s) { return arena_alloc_tbl(&s->text.storage); }

    // Handle zero represents null. A failed lookup and a successful lookup
    // of zero have different semantics, so keep the result separate.
    template<SQOpcode op>
    static SQInteger table(A64ArenaStorage *s, SQInteger id, SQInteger key, SQInteger input) {
        if(id <= 0 || id >= s->text.storage.tbl_len) return 0;
        switch(op) {
        case _OP_EXISTS: s->tableValue = arena_tbl_exists(&s->text.storage, id, key); return 1;
        case _OP_GET: return arena_tbl_get(&s->text.storage, id, key, &s->tableValue);
        case _OP_DELETE: return arena_tbl_del(&s->text.storage, id, key, &s->tableValue);
        case _OP_SET: return arena_tbl_set(&s->text.storage, id, key, input);
        case _OP_NEWSLOT: return arena_tbl_newslot(&s->text.storage, id, key, input);
        default: return 0;
        }
    }

    static const ArenaString *join(ArenaExecution *exec, SQJitArenaArr *a, const ArenaString *sep) {
        if(!a) return nullptr;
        return arena_join(exec, a->len, sep, [&](SQInteger i) -> const ArenaString & {
            return *(const ArenaString *)(uintptr_t)a->data[i];
        });
    }

    // A slice or a computed string can have the same bytes as a literal
    // at a different address. Copy keys on insertion into the table's
    // lifetime and compare their full contents on every access.
    template<SQOpcode op>
    static SQInteger textTable(A64ArenaStorage *s, SQInteger id, const ArenaString *key, SQInteger value) {
        if(id <= 0 || id >= s->text.storage.tbl_len) return 0;
        if(op == _OP_EXISTS) {
            s->tableValue = arena_text_table<op>(&s->text, id, key, 0);
            return 1;
        }
        if(op == _OP_DELETE || op == _OP_GET) value = (SQInteger)(uintptr_t)&s->tableValue;
        return arena_text_table<op>(&s->text, id, key, value);
    }

    template<SQOpcode op>
    static const void *tableHelper(bool byContent) {
        return byContent ? (const void *)textTable<op> : (const void *)table<op>;
    }

    ~A64ArenaStorage() {
        while(blocks) {
            Block *old = blocks;
            blocks = blocks->previous;
            delete old;
        }
        while(pages) {
            auto *page = pages;
            pages = page->previous;
            for(int n = 0; n < page->len; ++n) {
                auto &arr = page->entries[n];
                if(arr.data != arr.inline_data) std::free(arr.data);
            }
            delete page;
        }
        arena_destroy(&text.storage);
    }

    static SQInteger *expand(A64ArenaStorage *s, SQInteger words) {
        if(!arena_reserve(&s->text.storage, sizeof(Block))) return nullptr;
        auto *block = new(std::nothrow) Block;
        if(!block) return nullptr;
        block->previous = s->blocks;
        s->blocks = block;
        // A root-loop rewind may keep using this new block. No object
        // allocated since its header can survive the next backedge.
        s->mark = block->words;
        s->next = block->words + words;
        s->limit = block->words + 4096;
        return block->words;
    }

    static SQJitArenaArr *create(A64ArenaStorage *s, SQInteger count, SQInteger fill, SQInteger site)
    {
        if(count < 0 || count > (1 << 20)) return nullptr;
        if(site >= 0 && s->reuse[site]) {
            auto *a = s->reuse[site];
            if(count > a->cap) return nullptr;
            std::fill_n(a->data, count, fill);
            a->len = count;
            return a;
        }
        SQJitArenaArr *a;
        if(s->text.storage.arr_len < s->text.storage.arr_cap) {
            SQInteger id = arena_filled_array(&s->text.storage, count, fill);
            if(!id) return nullptr;
            a = &s->text.storage.arrs[id];
        } else {
            if(s->extraArrays + s->text.storage.arr_len >= (1 << 18)) return nullptr;
            if(!s->pages || s->pages->len == PageSize) {
                if(!arena_reserve(&s->text.storage, sizeof(Page))) return nullptr;
                auto *page = new(std::nothrow) Page;
                if(!page) return nullptr;
                page->previous = s->pages;
                page->len = 0;
                s->pages = page;
            }
            a = &s->pages->entries[s->pages->len++];
            ++s->extraArrays;
            arena_init_array(a);
            if(!arena_fill_new(&s->text.storage, *a, count, fill)) return nullptr;
        }
        if(site >= 0) s->reuse[site] = a;
        return a;
    }

    // The planner permits only indexed access to a mixed array. Each
    // element is a payload/tag pair and bounds use the logical length.
    static SQJitArenaArr *createTagged(A64ArenaStorage *s, SQInteger count, SQInteger fill, SQInteger tag)
    {
        if(count < 0 || count > (1 << 19)) return nullptr;
        auto *a = create(s, count*2, fill, -1);
        if(!a) return nullptr;
        for(SQInteger i = 0; i < count; ++i) a->data[i*2+1] = tag;
        a->len = a->cap = count;
        return a;
    }

    static SQJitArenaArr *grow(A64ArenaStorage *s, SQJitArenaArr *a, SQInteger value)
    {
        return arena_append_value(&s->text.storage, a, value) ? a : nullptr;
    }
};

static_assert(offsetof(A64ArenaStorage, text) == 0 && offsetof(ArenaExecution, storage) == 0,
              "X19 addresses both text and container storage");

struct A64ArenaArtifact {
    enum { InputBase = 1024 }; // 512 payload slots followed by their tags
    std::vector<SQJitArenaInput> inputs;
    unsigned text_methods;
    SQObjectPtr split_key;
    bool text_matches(SQSharedState *, const SQObjectPtr &) const;
    A64Literals literals;
    SQJitCode entry, body;
    SQObjectType parameters[8], result;
    SQObjectPtr arrayConstructor;
    SQInteger delegates, fixedWords;
    unsigned arrayStages;
    std::vector<SQJitClassBinding> classes;
    std::vector<SQJitNumericBinding> numbers;
    std::vector<SQJitScalarBinding> functions;
    bool writesTemp, floating, scalar, records, tables, stringLength, tableLength, usesReceiver;
    using Body = SQInteger (*)(A64ArenaStorage *, SQInteger *);

    static bool runWithStorage(Body fn, SQInteger *slots, SQInteger fixedWords)
    {
        A64ArenaStorage storage;
        arena_init(&storage.text.storage, 1);
        storage.limit = storage.text.storage.obj_inline + 1024;
        storage.next = storage.text.storage.obj_inline + fixedWords;
        std::fill_n(storage.reuse, 32, nullptr);
        return fn(&storage, slots) != 0;
    }

    static SQInteger run(SQObjectPtr *stack, SQObjectPtr *out, SQClosure *cl, A64ArenaArtifact *a)
    {
        if(!cl || cl->_env || !cl->_root || sq_type(cl->_root->_obj) != OT_TABLE ||
           (a->usesReceiver && (sq_type(stack[0]) != OT_TABLE || _table(cl->_root->_obj) != _table(stack[0]))))
            return SQ_JIT_NATIVE_GUARD_FAILED;
        auto *p = cl->_function;
        auto *ss = p->_sharedstate;
        auto &ctx = sqjit_context(ss);
        auto *vm = ctx.active_vm;
        if(vm && ISREFCOUNTED(sq_type(vm->temp_reg)) &&
           (!a->writesTemp || ctx.active_logs || !SQJitWriteLog::CanReleaseInContext(ctx, vm->temp_reg)))
            return SQ_JIT_NATIVE_GUARD_FAILED;
        if(a->floating) {
            uint64_t fpcr;
            __asm__ volatile("mrs %0, fpcr" : "=r"(fpcr));
            if(fpcr != 0) return SQ_JIT_NATIVE_GUARD_FAILED;
        }
        if(!arena_delegates_match(ss, a->delegates)) return SQ_JIT_NATIVE_GUARD_FAILED;
        if(a->arrayStages && !array_methods_match(ss, a->arrayStages))
            return SQ_JIT_NATIVE_GUARD_FAILED;
        if(a->text_methods && !a->text_matches(ss, stack[0])) return SQ_JIT_NATIVE_GUARD_FAILED;
        if(a->tableLength && !arena_length_matches(ss->_table_default_delegate, OT_TABLE))
            return SQ_JIT_NATIVE_GUARD_FAILED;
        if(a->stringLength && !arena_length_matches(ss->_string_default_delegate, OT_STRING))
            return SQ_JIT_NATIVE_GUARD_FAILED;
        if(a->delegates & 8) {
            SQObjectPtr fn;
            const auto &del = ss->_array_default_delegate;
            if(sq_type(del) != OT_TABLE || !_table(del)->GetStr(_SC("pop"), 3, fn) ||
               sq_type(fn) != OT_NATIVECLOSURE) return SQ_JIT_NATIVE_GUARD_FAILED;
            auto *pop = _nativeclosure(fn);
            if(pop->_env || !sq_nativeclosure_is_array_pop(pop) || pop->_nparamscheck != 1 ||
               pop->_typecheck.size() != 1 || pop->_typecheck[0] != _RT_ARRAY)
                return SQ_JIT_NATIVE_GUARD_FAILED;
        }
        if(sq_type(a->arrayConstructor) != OT_NULL) {
            SQObjectPtr fn;
            if(!_table(stack[0])->GetRaw(a->arrayConstructor, fn) || sq_type(fn) != OT_NATIVECLOSURE ||
               _nativeclosure(fn)->_env || !sq_nativeclosure_is_base_array(_nativeclosure(fn)))
                return SQ_JIT_NATIVE_GUARD_FAILED;
        }
        if((!a->classes.empty() && !sqjit_class_bindings_match(a->classes, stack, cl)) ||
           !sqjit_numbers_match(a->numbers, stack, cl)) return SQ_JIT_NATIVE_GUARD_FAILED;
        for(const auto &binding : a->functions) {
            const auto &expected = _weakref(binding.target)->_obj;
            SQObjectPtr value;
            if(sq_type(expected) != OT_CLOSURE || _closure(expected)->_env ||
               !_closure(expected)->_root || sq_type(_closure(expected)->_root->_obj) != OT_TABLE ||
               _table(_closure(expected)->_root->_obj) != _table(stack[0]) ||
               !_table(stack[0])->GetRaw(binding.key, value) || sq_type(value) != OT_CLOSURE ||
               _closure(value) != _closure(expected)) return SQ_JIT_NATIVE_GUARD_FAILED;
        }
        SQInteger slots[InputBase + SQJitArenaInput::Limit];
        // The caller keeps string arguments alive for this invocation.
        // Views stay in this frame, like the captured input descriptors.
        ArenaString strings[8];
        slots[0] = 0; // Root lookups are statically resolved and guarded.
        for(SQInteger n = 1; n < p->_nparameters; ++n) {
            if(sq_type(stack[n]) != a->parameters[n]) return SQ_JIT_NATIVE_GUARD_FAILED;
            if(a->parameters[n] == OT_TABLE) slots[n] = 0;
            else if(a->parameters[n] == OT_STRING) {
                auto *str = _string(stack[n]);
                strings[n] = {str->_val, str->_len};
                slots[n] = (SQInteger)(uintptr_t)&strings[n];
            } else std::memcpy(&slots[n], &stack[n]._unVal, sizeof(SQInteger));
        }
        ArenaInputs borrowed;
        if(!a->inputs.empty() && !borrowed.bind(a->inputs, cl, stack, slots + InputBase,
            [&](SQInteger n, SQInteger value) { slots[n] = value; }))
            return SQ_JIT_NATIVE_GUARD_FAILED;
        Body fn = reinterpret_cast<Body>(a->body.Entry());
        bool success = a->scalar ? fn(nullptr, slots) != 0 : runWithStorage(fn, slots, a->fixedWords);
        if(!success) return SQ_JIT_NATIVE_GUARD_FAILED;
        if(vm && a->writesTemp) vm->temp_reg.Null();
        if(a->result == OT_FLOAT) {
            SQFloat f;
            std::memcpy(&f, slots, sizeof(f));
            *out = f;
        } else if(a->result == OT_BOOL) *out = (slots[0] != 0);
        else *out = slots[0];
        if(sqjit_diag_trace_enabled(p)) {
            auto kind = a->scalar ? _SC("scalar") : a->records ? _SC("record") :
                        !a->classes.empty() ? _SC("object") : a->tables ? _SC("table") : _SC("array");
            scprintf(_SC("[sqjit] executed native %s arena '%s'\n"), kind, sqjit_diag_proto_name(p));
        }
        return SQ_JIT_NATIVE_RETURNED;
    }
};

// AAPCS64 returns the comparison in X0 and its guard status in X1.
struct A64SortResult { SQInteger order, failed; };
using A64Compare = A64SortResult (*)(SQInteger, SQInteger);
static SQJitArenaArr *arena_sort(A64ArenaStorage *, SQJitArenaArr *arr, A64Compare compare)
{
    auto cmp = [&](SQInteger left, SQInteger right, SQInteger &order) {
        auto result = compare(left, right);
        order = result.order;
        return !result.failed;
    };
    return arena_heap_sort(*arr, cmp) ? arr : nullptr;
}

struct A64ArenaOptions { static constexpr bool extended = true; };

// Scalar double operations with unfilled source and destination fields. The entry guards both FPCR and the native bindings.
static uint32_t arena_unary_instruction(SQInteger kind)
{
    switch(kind) {
    case SQ_NATIVE_MATH_SQRT: return 0x1e61c000u; // fsqrt
    case SQ_NATIVE_MATH_FABS: return 0x1e60c000u; // fabs
    case SQ_NATIVE_MATH_FLOOR: return 0x1e654000u; // frintm
    case SQ_NATIVE_MATH_CEIL: return 0x1e64c000u; // frintp
    default: return 0;
    }
}

struct A64ArenaCompiler : SQJitArenaPlan<A64ArenaOptions> {
    SQJitA64Buffer code = {};
    bool ok = true;
    std::vector<SQJitA64Reloc> branches;
    std::vector<int> regs, fpRegs;
    std::vector<SQJitA64Reloc> failures;
    struct Live { int reg, fp, offset; };
    std::vector<Live> ancestors;
    int savedFP = 0;
    int slotBase = 0;
    int offset(int k) const { return (slotBase+k)*8; }
    uint64_t active = 1, recursive = 0;
    struct CallSite { SQInteger offset; int target; bool tail; };
    std::vector<CallSite> calls;
    // Internal calls use only scratch registers for incoming raw payloads.
    // X9 computes the next frame address. X28 bounds the entire frame.
    const int argument[8] = {0, 1, 2, 3, 10, 11, 16, 17};
    int budget = 2048;
    SQInteger rewindHeader = -1;
    int fixedWords = 0;
    bool repeated = false;
    int tag(int slot) const { return offset(slot) + 512*8; }
    void setTag(int k, AKind kind) {
        imm(10, kind);
        str(10, 20, tag(k));
    }
    bool nested = false;
    unsigned arrayStages = 0;
    SQInteger reductionStart = -1;
    int cachedArray = -1;

    static bool liveAcrossCall(const ArenaUnit &u, int ip, int k) {
        // The result is assigned after the call, replacing the old slot.
        return ip+1 < u.proto->_ninstructions && !u.analysis.facts[ip].writes.test(k) &&
               u.analysis.live_in[ip+1].test(k);
    }

    // X19 and X20 address storage and spill slots. Each bytecode slot has
    // one location on every edge. Mixed-use slots carry raw bits.
    // Leave X0-X3 for helper arguments and X9-X11, X16-X17 for scratch.
    void allocate(const ArenaUnit &u) {
        std::vector<int> visits(u.proto->_stacksize), order;
        std::vector<int> fp(visits.size()), general(visits.size()), across(visits.size());
        bool calls = false;
        for(int k = 0; k < u.proto->_stacksize; ++k) order.push_back(k);
        for(int ip = 0; ip < u.proto->_ninstructions; ++ip) {
            if(u.state[ip].empty()) continue;
            const auto &f = u.analysis.facts[ip];
            const auto &i = u.proto->_instructions[ip];
            const bool external = !slotBase && i.op == SQJIT_OP_MATH && !arena_unary_instruction(i._arg3);
            calls |= external;
            for(int k : order) {
                if(external && liveAcrossCall(u, ip, k)) ++across[k];
                if(f.reads.test(k) || f.writes.test(k)) ++visits[k];
                if(f.reads.test(k)) {
                    // The VM reuses temporary slots for different types.
                    // Resolved field names and call targets consume no data
                    // register. Count the remaining reads by register bank.
                    const auto kind = u.state[ip][k].kind;
                    if(kind == AK_FLOAT) ++fp[k];
                    else if(kind != AK_STR_LIT && (kind < AK_PREP_CTOR || kind > AK_PREP_ARRAY_CTOR))
                        ++general[k];
                }
            }
        }
        std::stable_sort(order.begin(), order.end(), [&](int x, int y) { return visits[x] > visits[y]; });
        regs.assign(order.size(), -1);
        fpRegs.assign(order.size(), -1);
        const int pool[] = {21,22,23,24,25,26,27,28,4,5,6,7,8,12,13,14,15};
        uint32_t occupied = recursive ? 1u << 28 : 0, occupiedFP = 0;
        for(auto &v : ancestors) {
            if(v.reg >= 0) occupied |= 1u << v.reg;
            if(v.fp >= 0) occupiedFP |= 1u << v.fp;
        }
        // AAPCS64 preserves the low 64 bits of V8-V15. Save the ones
        // we need once per root invocation, outside the loop. Inlined
        // callees use the volatile pool and respect pinned caller slots.
        if(calls) {
            auto byCalls = order;
            std::stable_sort(byCalls.begin(), byCalls.end(), [&](int x, int y) { return across[x] > across[y]; });
            for(int k : byCalls) {
                if(!across[k] || savedFP == 8) break;
                if(fp[k] > general[k]) fpRegs[k] = 8 + savedFP++;
            }
        }
        size_t next = 0;
        int nextFP = 2;
        for(int k : order) {
            if(!visits[k]) break;
            if(fpRegs[k] >= 0) continue;
            while(nextFP < 32 && ((nextFP >= 8 && nextFP < 16) || (occupiedFP & (1u << nextFP)))) ++nextFP;
            while(next < sizeof(pool)/sizeof(*pool) && (occupied & (1u << pool[next]))) ++next;
            if(fp[k] > general[k] && nextFP < 32) fpRegs[k] = nextFP++;
            else if(next < sizeof(pool)/sizeof(*pool)) regs[k] = pool[next++];
        }
    }
    void mov(int dst, int src) { if(dst != src) ok &= sqjit_a64_emit_mov_reg(&code, dst, src); }
    void imm(int dst, SQInteger val) { ok &= sqjit_a64_emit_mov_imm_x(&code, dst, val); }
    void ldr(int dst, int base, int off) { ok &= sqjit_a64_emit_ldr_x(&code, dst, base, off); }
    void str(int src, int base, int off) { ok &= sqjit_a64_emit_str_x(&code, src, base, off); }
    void word(uint32_t v) { ok &= sqjit_a64_emit_u32(&code, v); }
    int get(int k, int tmp) {
        if(regs[k] >= 0) return regs[k];
        if(fpRegs[k] >= 0) word(0x9e660000u | (fpRegs[k] << 5) | tmp);
        else ldr(tmp, 20, offset(k));
        return tmp;
    }
    int output(int k, int tmp = 9) const { return regs[k] < 0 ? tmp : regs[k]; }
    void put(int k, int r) {
        if(fpRegs[k] >= 0) word(0x9e670000u | (r << 5) | fpRegs[k]);
        else if(regs[k] < 0) str(r, 20, offset(k));
        else mov(regs[k], r);
    }
    // In a scalar leaf, unused volatile FP registers survive every backedge.
    // Keep expensive double literals there instead of synthesizing the same
    // bits in an integer scratch register on every iteration.
    std::vector<std::pair<SQInteger,int>> fpLiterals;
    void cacheLiterals(const ArenaUnit &u) {
        int reg = 31;
        auto cache = [&](int slot, const SQObjectPtr &literal) {
            if(fpRegs[slot] < 0 || sq_type(literal) != OT_FLOAT) return;
            const auto raw = bits(literal);
            if(!(raw & 0xffffffffffffULL)) return; // includes every FMOV immediate
            for(auto &entry : fpLiterals) if(entry.first == raw) return;
            while(reg >= 16 && std::find(fpRegs.begin(), fpRegs.end(), reg) != fpRegs.end()) --reg;
            if(reg < 16) return;
            imm(9, raw);
            word(0x9e670000u | (9 << 5) | reg); // fmov Dd,x9
            fpLiterals.emplace_back(raw, reg--);
        };
        int start = u.proto->_ninstructions;
        for(int ip = start-1; ip >= 0 && reg >= 16; --ip) {
            if(u.state[ip].empty()) continue;
            const auto &i = u.proto->_instructions[ip];
            if(i.op == _OP_JMP && i._arg1 < 0) start = std::min(start, ip + 1 + i._arg1);
            if(ip < start) continue;
            if(i.op == _OP_LOAD || i.op == _OP_DLOAD) cache(i._arg0, u.proto->_literals[i._arg1]);
            if(i.op == _OP_DLOAD) cache(i._arg2, u.proto->_literals[i._arg3]);
        }
    }
    void constant(int k, SQInteger v) {
        if(fpRegs[k] >= 0) for(auto &entry : fpLiterals) {
            if(entry.first != v) continue;
            word(0x1e604000u | (entry.second << 5) | fpRegs[k]); // fmov Dd,Dn
            return;
        }
        if(fpRegs[k] >= 0 && sqjit_a64_emit_fmov_imm(&code, fpRegs[k], (uint64_t)v)) return;
        int r = output(k);
        imm(r, v);
        put(k, r);
    }
    void copy(int dst, int src) {
        if(fpRegs[dst] >= 0 && fpRegs[src] >= 0) {
            if(dst != src) word(0x1e604000u | (fpRegs[src] << 5) | fpRegs[dst]);
        } else put(dst, get(src, 9));
    }
    void cmp(int x, int y) { ok &= sqjit_a64_emit_cmp_reg(&code, x, y); }
    void zero(int x) { ok &= sqjit_a64_emit_cmp_imm(&code, x, 0); }
    SQInteger jump(int cond) {
        SQInteger at = -1;
        if(cond < 0) ok &= sqjit_a64_emit_b_placeholder(&code, &at);
        else ok &= sqjit_a64_emit_bcond_placeholder(&code, cond, &at);
        return at;
    }
    void bind(SQInteger at, int cond) {
        if(ok) ok &= sqjit_a64_patch_branch(&code, at, code.size, cond >= 0, cond < 0 ? 0 : cond);
    }
    void branch(int target, int cond = -1) {
        branches.push_back({jump(cond),target,(unsigned char)(cond < 0 ? 0 : cond),cond >= 0});
    }
    void guard(int cond = -1) {
        failures.push_back({jump(cond),-1,(unsigned char)(cond < 0 ? 0 : cond),cond >= 0});
    }
    // A storage operation returns zero on failure. Search, equality
    // and the cursor reset have no failure signal in X0.
    enum class CallKind { Storage, Value, Math, Internal };
    void preserve(const ArenaUnit &u, int ip, CallKind kind, bool store) {
        // The registers pinned by inline callers are live as well. External
        // helpers obey AAPCS64, internal calls can reuse the entire pool.
        auto transfer = [&](const Live &v) {
            if(v.fp >= 0) {
                if(v.fp >= 8 && v.fp < 16) return; // Only assigned in the root.
                if(store) ok &= sqjit_a64_emit_str_float(&code, v.fp, 20, v.offset);
                else ok &= sqjit_a64_emit_ldr_float(&code, v.fp, 20, v.offset);
            } else if(v.reg >= 0 && (kind == CallKind::Internal || v.reg < 19)) {
                if(store) str(v.reg, 20, v.offset);
                else ldr(v.reg, 20, v.offset);
            }
        };
        for(const auto &v : ancestors) transfer(v);
        for(size_t k = 0; k < regs.size(); ++k)
            if(u.analysis.live_in[ip].test(k) && (kind == CallKind::Storage || kind == CallKind::Value || liveAcrossCall(u, ip, k)))
                transfer({regs[k], fpRegs[k], offset(k)});
    }
    void call(const void *fn, const ArenaUnit &u, int ip, CallKind kind = CallKind::Storage) {
        if(!fpLiterals.empty()) { ok = false; return; } // volatile constants require a leaf
        cachedArray = -1;
        preserve(u, ip, kind, true);
        if(kind != CallKind::Math) mov(0, 19);
        imm(16, (SQInteger)(intptr_t)fn);
        ok &= sqjit_a64_emit_blr_x16(&code);
        if(kind == CallKind::Storage) { zero(0); guard(SQ_JIT_A64_EQ); }
        preserve(u, ip, kind, false);
    }
    // Return the address in X0. Object headers hold the class number,
    // record headers hold a bitmap of initialized fields.
    void objectStorage(const ArenaUnit &u, int ip, int words) {
        // An allocation site outside every enclosing loop executes at
        // most once. Give each expansion a distinct stable offset.
        if(!repeated && fixedWords + words <= 1024) {
            int off = offsetof(A64ArenaStorage,text) + offsetof(SQJitObjArena,obj_inline) + fixedWords*8;
            if(off <= 4095) ok &= sqjit_a64_emit_add_imm(&code, 0, 19, off);
            else { imm(9, off); ok &= sqjit_a64_emit_add_reg(&code, 0, 19, 9); }
            fixedWords += words;
        } else {
            // Fast allocation never moves an earlier instance.
            ldr(0, 19, offsetof(A64ArenaStorage,next));
            ldr(10, 19, offsetof(A64ArenaStorage,limit));
            ok &= sqjit_a64_emit_add_imm(&code, 9, 0, words*8);
            cmp(9, 10);
            auto slow = jump(SQ_JIT_A64_HI);
            str(9, 19, offsetof(A64ArenaStorage,next));
            auto ready = jump(-1);
            bind(slow, SQ_JIT_A64_HI);
            imm(1, words);
            call((const void *)A64ArenaStorage::expand, u, ip);
            bind(ready, -1);
        }
    }
    // Reuse a descriptor only if its previous value is dead at this
    // allocation and no container could still hold an alias. Sites are
    // unique across units. An acyclic helper can reuse a private array
    // between calls if its caller cannot receive that array.
    void create(const ArenaUnit &u, int ip, int dst, int args) {
        int site = u.arr_site_at[ip];
        if(site < 0 || site >= 32) { ok = false; return; }
        bool reuse = !nested && !recursive && u.ret_type.kind != AK_ARR &&
                     classes.empty() && tbl_val_types.empty();
        for(int k = 0; reuse && k < u.proto->_stacksize; ++k) {
            const auto &v = u.state[ip][k];
            if(u.analysis.live_in[ip].test(k) && v.kind == AK_ARR && (v.mask & (1u << site))) reuse = false;
        }
        if(args < 0) { imm(1, 0); imm(2, 0); }
        else { mov(1, get(args+1, 1)); mov(2, get(args+2, 2)); }
        if(arr_elem_types[site].kind == AK_MIXED) {
            if(args < 0) { ok = false; return; }
            auto fill = u.state[ip][args+2].kind;
            if(fill != AK_INT && fill != AK_FLOAT && fill != AK_NULL) { ok = false; return; }
            imm(3, fill);
            call((const void *)A64ArenaStorage::createTagged, u, ip);
        } else {
            imm(3, reuse ? site : -1);
            call((const void *)A64ArenaStorage::create, u, ip);
        }
        if(dst != 255) put(dst, 0);
    }
    // X1 holds the descriptor and X2 the appended value on both paths.
    void append(const ArenaUnit &u, int ip, int dst) {
        ldr(9, 1, offsetof(SQJitArenaArr,len));
        ldr(10, 1, offsetof(SQJitArenaArr,cap));
        cmp(9, 10);
        auto slow = jump(SQ_JIT_A64_HS);
        ldr(10, 1, offsetof(SQJitArenaArr,data));
        word(0xf8297942u); // str x2, [x10, x9, lsl #3]
        ok &= sqjit_a64_emit_add_imm(&code, 9, 9, 1);
        str(9, 1, offsetof(SQJitArenaArr,len));
        if(dst != 255) put(dst, 1);
        auto done = jump(-1);
        bind(slow, SQ_JIT_A64_HS);
        call((const void *)A64ArenaStorage::grow, u, ip);
        if(dst != 255) put(dst, 0);
        bind(done, -1);
    }
    int array(const ArenaUnit &u, int ip, int k) {
        const auto &t = u.state[ip][k];
        if(t.kind != AK_ARR) { ok = false; return 9; }
        int ptr = get(k, 9);
        if(t.nullable) { zero(ptr); guard(SQ_JIT_A64_EQ); }
        return ptr;
    }
    // X16 and X17 hold one descriptor within a basic block. Invalidate
    // on rebinding, control flow joins and any operation that can resize
    // through an alias. Each subscript still gets an unsigned range check.
    int checkedIndex(const ArenaUnit &u, int ip, int receiver, int key, bool literal = false) {
        static_assert(offsetof(SQJitArenaArr,data) == 0 && offsetof(SQJitArenaArr,len) == 8,
                      "paired load requires adjacent data and length");
        if(cachedArray != receiver) {
            int ptr = array(u, ip, receiver);
            word(0xa9404410u | (ptr << 5)); // ldp x16,x17,[ptr]
            cachedArray = receiver;
        }
        int index = 10;
        if(literal) imm(10, _integer(u.proto->_literals[key]));
        else index = get(key, 10);
        cmp(index, 17);
        guard(SQ_JIT_A64_HS);
        return index;
    }

    void toFP(int d, int r, AKind kind) {
        if(kind == AK_FLOAT) word(0x9e670000u | (r << 5) | d); // fmov Dd, Xn
        else if(kind == AK_INT) ok &= sqjit_a64_emit_scvtf_float_x(&code, d, r);
        else ok = false;
    }
    void fromFP(int r) { word(0x9e660000u | r); } // fmov Xd, D0
    int number(int k, int tmp, AKind kind) {
        if(kind == AK_FLOAT && fpRegs[k] >= 0) return fpRegs[k];
        toFP(tmp, get(k, 9+tmp), kind);
        return tmp;
    }
    void truth(int k, AKind kind) {
        int r = get(k, 9);
        if(kind == AK_FLOAT) {
            toFP(0, r, kind);
            word(0x1e602008u); // fcmp d0, #0.0
        } else if(kind == AK_INT || kind == AK_BOOL || kind == AK_NULL || handle(kind)) zero(r);
        else ok = false;
    }
    A64Literals literals;
    SQInteger bits(const SQObjectPtr &v) {
        if(sq_type(v) == OT_STRING) {
            // Preserve byte lengths, including embedded NULs. One stable
            // address per distinct literal also supports word-key tables.
            std::basic_string<SQChar> key(_stringval(v), _string(v)->_len);
            auto it = literals.emplace(std::move(key), ArenaString{}).first;
            it->second = {it->first.data(), (SQInteger)it->first.size()};
            return (SQInteger)(intptr_t)&it->second;
        }
        if(sq_type(v) == OT_NULL) return 0;
        SQInteger raw;
        std::memcpy(&raw, &v._unVal, sizeof(raw));
        return raw;
    }
    // Both guarded calls and inlined numeric helpers leave the result in D0.
    bool math(const ArenaUnit &u, int ip, const SQNativeMathSpec *spec, int x, int y) {
        if(!spec) return false;
        auto argument = [&](int d, int slot) {
            const int src = number(slot, d, u.state[ip][slot].kind);
            if(src != d) word(0x1e604000u | (src << 5) | d); // fmov Dd,Dn
        };
        argument(0, x);
        if(spec->nargs == 2) argument(1, y);
        if(auto op = arena_unary_instruction(spec->kind)) word(op);
        else if(spec->nargs == 1 && spec->unary) call((const void *)spec->unary, u, ip, CallKind::Math);
        else if(spec->nargs == 2 && spec->binary) call((const void *)spec->binary, u, ip, CallKind::Math);
        else return false;
        return ok;
    }
    // Keep integer arithmetic exact until either input requires conversion.
    // A null operand replays in the VM before any caller state is published.
    bool mixedBinary(SQOpcode op, int dst, int left, int right, const std::vector<AType> &st) {
        if(op != _OP_ADD && op != _OP_SUB && op != _OP_MUL) return false;
        const bool floating = st[left].kind == AK_FLOAT || st[right].kind == AK_FLOAT;
        auto compareTag = [&](int k) {
            ldr(11, 20, tag(k));
            ok &= sqjit_a64_emit_cmp_imm(&code, 11, AK_INT);
        };
        static_assert(AK_NULL < AK_INT && AK_INT < AK_FLOAT, "numeric tag order");
        SQInteger done = -1;
        if(!floating) {
            SQInteger toDouble[2];
            int count = 0;
            for(int k : {left, right}) if(st[k].kind == AK_MIXED) {
                compareTag(k);
                guard(SQ_JIT_A64_LT);
                toDouble[count++] = jump(SQ_JIT_A64_NE);
            }
            const int x = get(left,9), y = get(right,10);
            if(op == _OP_ADD) ok &= sqjit_a64_emit_add_reg(&code,9,x,y);
            else if(op == _OP_SUB) ok &= sqjit_a64_emit_sub_reg(&code,9,x,y);
            else ok &= sqjit_a64_emit_mul_reg(&code,9,x,y);
            put(dst,9);
            setTag(dst,AK_INT);
            done = jump(-1);
            for(int i = 0; i < count; ++i) bind(toDouble[i],SQ_JIT_A64_NE);
        }
        auto asDouble = [&](int k, int tmp) {
            if(st[k].kind != AK_MIXED) return number(k,tmp,st[k].kind);
            int value = get(k,9);
            compareTag(k);
            guard(SQ_JIT_A64_LT);
            toFP(tmp,value,AK_FLOAT);
            auto ready = jump(SQ_JIT_A64_NE);
            toFP(tmp,value,AK_INT);
            bind(ready,SQ_JIT_A64_NE);
            return tmp;
        };
        const int x = asDouble(left,0), y = asDouble(right,1);
        ok &= sqjit_a64_emit_fop_float(&code,op,0,x,y);
        fromFP(9);
        put(dst,9);
        if(!floating) {
            setTag(dst,AK_FLOAT);
            bind(done,-1);
        }
        return ok;
    }
    bool emit(const ArenaUnit &u, int ip);
    int planCalls();
    bool emitCallees();
    bool comparator(const ArenaUnit &u);
    int integerSelect(const ArenaUnit &u, int ip);
    bool body(const ArenaUnit &u);
    bool expand(const ArenaUnit &u, int ip, int uid, bool ctor = false);
    bool invoke(const ArenaUnit &u, int ip);
    bool field(const ArenaUnit &u, int ip, int receiver, SQString *key);
    void finish(int result) {
        if(!slotBase) str(result, 20, 0);
        else mov(0, result);
        branch(-2);
    }
    bool build(SQFunctionProto *p, SQObjectPtr *stack, SQClosure *cl, SQJitNative *native,
               SQJitCompileAttempt &analysis, SQFunctionProto *original = nullptr, bool scalarCalls = false);
};

// The planner caps the graph at 48 units. Compute reachability once so
// each member of a cycle gets one body, even with several incoming edges.
int A64ArenaCompiler::planCalls()
{
    if(units.size() == 1) return 0;
    std::vector<uint64_t> reach(units.size());
    std::vector<SQInteger> targets;
    int words = 0;
    for(size_t n = 0; n < units.size(); ++n) {
        const auto &u = units[n];
        // Each acyclic inline path uses a unit at most once, plus one
        // scratch word per unit for a constructor or the return address.
        words += u.proto->_stacksize + 1;
        targets.clear();
        for(int ip = 0; ip < u.proto->_ninstructions; ++ip) {
            const auto &i = u.proto->_instructions[ip];
            if(!u.state[ip].empty() && (i.op == _OP_CALL || i.op == _OP_TAILCALL))
                callees(u.state[ip][i._arg1], targets);
        }
        for(auto target : targets) reach[n] |= 1ull << target;
    }
    for(size_t k = 0; k < units.size(); ++k)
        for(auto &mask : reach)
            if(mask & (1ull << k)) mask |= reach[k];
    for(size_t k = 0; k < units.size(); ++k)
        recursive |= reach[k] & (1ull << k);
    return recursive ? words : 0;
}

bool A64ArenaCompiler::emitCallees()
{
    if(!recursive) return true;
    struct Label { SQInteger entry, resume; };
    std::vector<Label> labels(units.size());
    // BL only changes LR. The physical SP stays at the root so a guard at
    // any depth can discard all private frames via the same failure exit.
    slotBase = 1;
    repeated = true;
    for(size_t k = 0; k < units.size(); ++k) {
        active = 1ull << k;
        if(!(recursive & active)) continue;
        const auto &u = units[k];
        if(u.kind == U_CTOR || u.proto->_nparameters > 8) return false;
        allocate(u);
        labels[k].entry = code.size;
        str(30, 20, 0);
        labels[k].resume = code.size;
        for(int n = 0; n < u.proto->_nparameters; ++n)
            if(u.analysis.live_in[0].test(n)) put(n, argument[n]);
        if(!body(u)) return false;
        ldr(30, 20, 0);
        word(0xd65f03c0u); // ret
    }
    for(const auto &site : calls) {
        const auto &label = labels[site.target];
        if(site.tail) ok &= sqjit_a64_patch_branch(&code, site.offset, label.resume, false, 0);
        else ok &= sqjit_a64_patch_call(&code, site.offset, label.entry);
    }
    return ok;
}

// Inline acyclic calls with distinct spill ranges and pinned caller slots.
bool A64ArenaCompiler::expand(const ArenaUnit &u, int ip, int uid, bool ctor)
{
    if(uid < 0 || (size_t)uid >= units.size()) return false;
    const auto &callee = units[uid];
    const auto &i = u.proto->_instructions[ip];
    const int base = i._arg2, extent = u.proto->_stacksize;
    if(callee.proto->_nparameters != i._arg3 ||
       slotBase + extent + 1 + callee.proto->_stacksize >= 512) return false;
    if(recursive & (1ull << uid)) {
        if(ctor || i._arg3 > 8) return false;
        // A tail call from the outermost unit of a private frame can
        // reuse its space and the already saved return address.
        const bool tail = slotBase == 1 && i.op == _OP_TAILCALL;
        const int bytes = offset(extent);
        if(!tail) {
            ok &= sqjit_a64_emit_add_imm(&code, 9, 20, bytes);
            cmp(9, 28);
            guard(SQ_JIT_A64_HI);
            preserve(u, ip, CallKind::Internal, true);
        }
        for(int k = 0; k < i._arg3; ++k)
            if(callee.analysis.live_in[0].test(k)) mov(argument[k], get(base+k, argument[k]));
        if(!tail) mov(20, 9);
        calls.push_back({jump(-1), uid, tail});
        if(tail) return ok;
        ok &= sqjit_a64_emit_sub_imm(&code, 20, 20, bytes);
        preserve(u, ip, CallKind::Internal, false);
        return ok;
    }
    if(active & (1ull << uid)) return false;
    const auto pinned = ancestors.size();
    for(int k = 0; k < extent; ++k)
        if(u.analysis.live_in[ip].test(k) && (regs[k] >= 0 || fpRegs[k] >= 0))
            ancestors.push_back({regs[k], fpRegs[k], offset(k)});
    auto callerRegs = std::move(regs), callerFP = std::move(fpRegs);
    if(ctor) str(0, 20, offset(extent));
    const int parent = slotBase;
    slotBase += extent+1;
    allocate(callee);
    for(int k = 0; k < i._arg3; ++k) {
        if(!callee.analysis.live_in[0].test(k)) continue;
        if(!k && ctor) { put(k, 0); continue; }
        int src = base+k;
        // An inlined method may have several callers with different
        // scalar types. Pass its tag even if the payload stays pinned.
        if(callee.state[0][k].kind == AK_MIXED) {
            const auto &arg = u.state[ip][src];
            if((arg.kind != AK_INT && arg.kind != AK_FLOAT) || arg.nullable) return false;
            setTag(k, arg.kind);
        }
        // A read-only parameter can borrow its pinned caller register.
        // The callee can still use its own spill area across helper calls.
        bool written = false;
        for(const auto &facts : callee.analysis.facts)
            if(facts.writes.test(k)) { written = true; break; }
        if(!written && (callerRegs[src] >= 0 || callerFP[src] >= 0)) {
            regs[k] = callerRegs[src];
            fpRegs[k] = callerFP[src];
            continue;
        }
        if(callerRegs[src] >= 0) put(k, callerRegs[src]);
        else {
            if(callerFP[src] >= 0) word(0x9e660009u | (callerFP[src] << 5));
            else ldr(9, 20, (parent+src)*8);
            put(k, 9);
        }
    }
    active |= 1ull << uid;
    if(!body(callee)) return false;
    active &= ~(1ull << uid);
    slotBase = parent;
    regs = std::move(callerRegs);
    fpRegs = std::move(callerFP);
    ancestors.resize(pinned);
    if(ctor) ldr(0, 20, offset(extent));
    return ok;
}

bool A64ArenaCompiler::invoke(const ArenaUnit &u, int ip)
{
    const auto &i = u.proto->_instructions[ip];
    const auto &st = u.state[ip];
    const auto &fn = st[i._arg1];
    int base = i._arg2;
    const auto &recv = st[base];
    cachedArray = -1;
    switch(fn.kind) {
    case AK_PREP_CTOR: {
        const auto &ci = classes[fn.ref_id];
        const int words = 1 + ((optional_fields || mixed_members) ? max_fields*2 : ci.binding.defaults.size());
        objectStorage(u, ip, words);
        imm(9, fn.ref_id);
        str(9, 0, 0);
        auto init = initializers.find(fn.ref_id);
        for(size_t k = 1; k <= ci.binding.defaults.size(); ++k) {
            if(init != initializers.end() && init->second[k-1] >= 0) {
                int src = base + init->second[k-1];
                if(fpRegs[src] >= 0) ok &= sqjit_a64_emit_str_float(&code, fpRegs[src], 0, k*8);
                else str(get(src,9), 0, k*8);
                continue;
            }
            auto v = bits(ci.binding.defaults[k-1]);
            if(v) imm(9, v);
            str(v ? 9 : 31, 0, k*8);
            if(tagged_field(ci.field_types[k-1])) {
                const auto type = sq_type(ci.binding.defaults[k-1]);
                if(type != OT_NULL && type != OT_INTEGER && type != OT_FLOAT) return false;
                imm(9, type == OT_NULL ? AK_NULL : type == OT_INTEGER ? AK_INT : AK_FLOAT);
                str(9, 0, (max_fields+k)*8);
            }
        }
        if(ci.ctor_unit >= 0 && init == initializers.end() &&
           !expand(u, ip, ci.ctor_unit, true)) return false;
        break;
    }
    case AK_PREP_METHOD: {
        if(recv.kind != AK_OBJ || !recv.mask || (recv.mask & ~fn.mask)) return false;
        int ptr = get(base, 9);
        if(recv.nullable) { zero(ptr); guard(SQ_JIT_A64_EQ); }
        if(recv.mask & (recv.mask-1)) ldr(10, ptr, 0);
        std::vector<SQInteger> done;
        uint32_t remaining = recv.mask;
        for(size_t k = 0; k < classes.size(); ++k) {
            if(!(remaining & (1u << k))) continue;
            remaining &= ~(1u << k);
            auto it = classes[k].method_unit.find(fn.str_lit);
            if(it == classes[k].method_unit.end()) return false;
            SQInteger next = -1;
            if(remaining) {
                ok &= sqjit_a64_emit_cmp_imm(&code, 10, k);
                next = jump(SQ_JIT_A64_NE);
            }
            if(!expand(u, ip, it->second)) return false;
            if(remaining) {
                done.push_back(jump(-1));
                bind(next, SQ_JIT_A64_NE);
            }
        }
        if(remaining) return false;
        for(auto end : done) bind(end, -1);
        break;
    }
    case AK_PREP_FREE: case AK_PREP_BASE:
        if(!expand(u, ip, fn.ref_id)) return false;
        break;
    case AK_PREP_TABLE_LEN:
        imm(10, sizeof(SQJitArenaIntTbl));
        ok &= sqjit_a64_emit_mul_reg(&code, 11, get(base, 9), 10);
        ldr(9, 19, offsetof(A64ArenaStorage, text) + offsetof(SQJitObjArena, tbls));
        ok &= sqjit_a64_emit_add_reg(&code, 9, 9, 11);
        ldr(0, 9, offsetof(SQJitArenaIntTbl, count));
        break;
    case AK_PREP_TEXT: {
        if(fn.ref_id == TEXT_SPLIT) {
            mov(1, get(base+1, 1));
            mov(2, get(base+2, 2));
            if(i._arg3 == 4) mov(3, get(base+3, 3));
            else mov(3, 31);
            call((const void *)arena_text_split, u, ip);
            break;
        }
        if(fn.ref_id == TEXT_ARRAY_JOIN || fn.ref_id == TEXT_JOIN) {
            mov(1, get(base, 1));
            if(i._arg3 == 2) mov(2, get(base+1, 2));
            else mov(2, 31);
            call(fn.ref_id == TEXT_JOIN ? (const void *)arena_text_join : (const void *)A64ArenaStorage::join, u, ip);
            break;
        }
        mov(1, get(base, 1));
        if(fn.ref_id == TEXT_INTEGER) {
            call((const void *)arena_text_integer, u, ip);
            break;
        }
        if(i._arg3 > 1) mov(2, get(base+1, 2));
        else mov(2, 31);
        if(i._arg3 == 3) mov(3, get(base+2, 3));
        else if(fn.ref_id == TEXT_FIND || fn.ref_id == TEXT_STRING_SPLIT) mov(3, 31);
        else ldr(3, 1, offsetof(ArenaString, length));
        switch(fn.ref_id) {
        case TEXT_FIND: call((const void *)arena_text_find, u, ip, CallKind::Value); break;
        case TEXT_STRING_SPLIT: call((const void *)arena_string_split, u, ip); break;
        case TEXT_SLICE: call((const void *)arena_text_range<0>, u, ip); break;
        case TEXT_LOWER: call((const void *)arena_text_range<1>, u, ip); break;
        case TEXT_UPPER: call((const void *)arena_text_range<-1>, u, ip); break;
        default: return false;
        }
        break;
    }
    case AK_PREP_LOOKUP:
        mov(1, get(i._arg1, 1));
        mov(2, get(base+1, 2));
        call((const void *)arena_lookup, u, ip);
        ok &= sqjit_a64_emit_sub_imm(&code, 0, 0, 2);
        break;
    case AK_PREP_PREDICATE:
        mov(1, get(i._arg1, 1));
        mov(2, get(base+1, 2));
        call((const void *)arena_predicate, u, ip, CallKind::Value);
        break;
    case AK_PREP_SCAN:
        mov(1, get(i._arg1, 1));
        mov(2, get(base+1, 2));
        imm(3, (SQInteger)(uintptr_t)_funcproto(u.proto->_functions[fn.ref_id])->_byte_scan.get());
        call((const void *)arena_scan, u, ip);
        ok &= sqjit_a64_emit_sub_imm(&code, 0, 0, 1);
        break;
    case AK_PREP_STRING_LEN:
        if(recv.kind == AK_PARTS) {
            ldr(0, get(base, 9), offsetof(ArenaParts, length));
            break;
        }
        if(!is_text(recv.kind) || recv.nullable) return false;
        if(recv.str_lit) imm(0, recv.str_lit->_len);
        else ldr(0, get(base, 9), offsetof(ArenaString, length));
        break;
    case AK_PREP_NUM:
        if(recv.kind != AK_INT && recv.kind != AK_FLOAT) return false;
        if(fn.ref_id == 0 && recv.kind == AK_INT) {
            toFP(0, get(base, 9), AK_INT);
            fromFP(0);
        } else if(fn.ref_id == 1 && recv.kind == AK_FLOAT) {
            toFP(0, get(base, 9), AK_FLOAT);
            word(0x9e780000u); // fcvtzs x0, d0
            // Saturating conversion and unordered inputs need VM semantics.
            ok &= sqjit_a64_emit_fcmp_float(&code, 0, 0);
            guard(6); // VS, unordered
            imm(9, INT64_MIN);
            cmp(0, 9);
            guard(SQ_JIT_A64_EQ);
            imm(9, INT64_MAX);
            cmp(0, 9);
            guard(SQ_JIT_A64_EQ);
        } else mov(0, get(base, 9));
        break;
    case AK_PREP_MATH: {
        const auto *spec = sq_native_math_spec((SQNativeMathKind)fn.ref_id);
        if(!spec || spec->nargs+1 != i._arg3) return false;
        if(i.op == _OP_CALL && i._arg0 != 255 && fpRegs[i._arg0] >= 0) {
            if(auto op = arena_unary_instruction(spec->kind)) {
                int src = number(base+1, 0, u.state[ip][base+1].kind);
                word(op | (src << 5) | fpRegs[i._arg0]);
                return ok;
            }
        }
        if(!math(u, ip, spec, base+1, base+2)) return false;
        fromFP(0);
        break;
    }
    default: return false;
    }
    if(i.op == _OP_TAILCALL) finish(0);
    else if(i._arg0 != 255) put(i._arg0, 0);
    return ok;
}

bool A64ArenaCompiler::field(const ArenaUnit &u, int ip, int receiver, SQString *key)
{
    const auto &i = u.proto->_instructions[ip];
    const auto &st = u.state[ip];
    const auto &obj = st[receiver];
    int off = -1, bit = -1;
    bool tagged = false, checkText = false;
    if(!key) {
        // Only immutable prototype literals have a finite identity set.
        // Reuse the ordinary field path (including its presence check) for
        // each alternative. An unexpected key must replay the whole call.
        const auto &index = st[i._arg2];
        if(obj.kind != AK_TBL || index.kind != AK_STR_LIT || !index.mask) return false;
        const int actual = get(i._arg2, 9);
        uint32_t remaining = index.mask;
        std::vector<SQInteger> done;
        for(size_t n = 0; n < key_literals.size(); ++n) {
            if(!(remaining & (1u << n))) continue;
            remaining &= ~(1u << n);
            imm(10, bits(SQObjectPtr(key_literals[n])));
            cmp(actual, 10);
            SQInteger next = -1;
            if(remaining) next = jump(SQ_JIT_A64_NE);
            else guard(SQ_JIT_A64_NE);
            if(!field(u, ip, receiver, key_literals[n])) return false;
            if(remaining) {
                done.push_back(jump(-1));
                bind(next, SQ_JIT_A64_NE);
            }
        }
        if(remaining) return false;
        for(auto end : done) bind(end, -1);
        return ok;
    }
    if(obj.kind == AK_TBL) {
        auto it = record_fields.find(key);
        if(it == record_fields.end()) return false;
        bit = (int)it->second.index;
        off = (1 + bit)*8;
    } else if(obj.kind != AK_OBJ) return false;
    else for(size_t k = 0; k < classes.size(); ++k) {
        if(!(obj.mask & (1u << k))) continue;
        auto it = classes[k].field_map.find(key);
        if(it == classes[k].field_map.end()) return false;
        int at = (1+it->second)*8;
        const auto &type = classes[k].field_types[it->second];
        if(off != -1 && (off != at || tagged != tagged_field(type))) return false;
        tagged = tagged_field(type);
        checkText |= is_text(type.kind) && sq_type(classes[k].binding.defaults[it->second]) == OT_NULL;
        off = at;
    }
    if(off < 0) return false;
    int ptr = get(receiver, 11);
    if(obj.nullable) { zero(ptr); guard(SQ_JIT_A64_EQ); }
    int dst = i._arg0;
    if(obj.kind == AK_TBL) {
        // Only NEWSLOT can initialize a field. Missing reads and assignments
        // replay in the VM, including any lookup on the default delegate.
        ldr(9, ptr, 0);
        imm(10, SQInteger(1) << bit);
        if(i.op == _OP_NEWSLOT) {
            ok &= sqjit_a64_emit_bitwise_reg(&code, BW_OR, 9, 9, 10);
            str(9, ptr, 0);
        } else {
            ok &= sqjit_a64_emit_bitwise_reg(&code, BW_AND, 9, 9, 10);
            zero(9);
            if(i.op == _OP_EXISTS) {
                ok &= sqjit_a64_emit_cset(&code, 9, SQ_JIT_A64_NE);
                put(dst, 9);
                return ok;
            }
            guard(SQ_JIT_A64_EQ);
        }
    }
    if(tagged) {
        // Null and +0.0 have identical payloads. Tags follow the payload
        // across a field access, a move or a join of control-flow paths.
        int kindOffset = off + max_fields*8;
        if(i.op == _OP_SET) {
            if(tagged_field(st[i._arg3])) ldr(10, 20, tag(i._arg3));
            else imm(10, st[i._arg3].kind);
            str(10, ptr, kindOffset);
        } else ldr(10, ptr, kindOffset);
        if(dst != 255) str(10, 20, tag(dst));
    }
    if(i.op == _OP_SET || i.op == _OP_NEWSLOT) {
        int src = i._arg3;
        if(fpRegs[src] >= 0) ok &= sqjit_a64_emit_str_float(&code, fpRegs[src], ptr, off);
        else str(get(src, 9), ptr, off);
        if(dst != 255) copy(dst, src);
    } else if(i.op == _OP_INC || i.op == _OP_PINC) {
        ldr(9, ptr, off);
        if(i._arg3 == 1) ok &= sqjit_a64_emit_add_imm(&code, 10, 9, 1);
        else ok &= sqjit_a64_emit_sub_imm(&code, 10, 9, 1);
        str(10, ptr, off);
        if(dst != 255) put(dst, i.op == _OP_PINC ? 9 : 10);
    } else if(i.op == _OP_COMPARITH) {
        int rhs = i._arg1 & 0xffff;
        ldr(9, ptr, off);
        if(st[rhs].kind == AK_FLOAT) {
            toFP(0, 9, AK_FLOAT);
            int y = number(rhs, 1, AK_FLOAT);
            ok &= sqjit_a64_emit_fop_float(&code, i._arg3 == '+' ? _OP_ADD :
                i._arg3 == '-' ? _OP_SUB : _OP_MUL, 0, 0, y);
            fromFP(9);
        } else {
            int y = get(rhs, 10);
            if(i._arg3 == '+') ok &= sqjit_a64_emit_add_reg(&code,9,9,y);
            else if(i._arg3 == '-') ok &= sqjit_a64_emit_sub_reg(&code,9,9,y);
            else ok &= sqjit_a64_emit_mul_reg(&code,9,9,y);
        }
        str(9, ptr, off);
        if(dst != 255) put(dst, 9);
    } else if(fpRegs[dst] >= 0) {
        ok &= sqjit_a64_emit_ldr_float(&code, fpRegs[dst], ptr, off);
    } else {
        ldr(output(dst), ptr, off);
        if(checkText) { zero(output(dst)); guard(SQ_JIT_A64_EQ); }
        put(dst, output(dst));
    }
    return ok;
}


bool A64ArenaCompiler::emit(const ArenaUnit &u, int ip)
{
    const auto &i = u.proto->_instructions[ip];
    const auto &st = u.state[ip];
    const int d = i._arg0, a = i._arg1, b = i._arg2, c = i._arg3;
    const SQOpcode op = (SQOpcode)i.op;
    // String searches and lookups use -1 for null. Only a null
    // comparison can consume that sentinel without replaying the VM.
    if(lookup_calls || (text_methods & (1u << TEXT_FIND))) {
        bool nulltest = (op == _OP_EQ || op == _OP_NE) &&
            (st[b].kind == AK_NULL || (c ? sq_type(u.proto->_literals[a]) == OT_NULL : st[a].kind == AK_NULL));
        if(!nulltest) for(int k = 0; k < u.proto->_stacksize; ++k)
            if(u.analysis.facts[ip].reads.test(k) && st[k].kind == AK_INT && st[k].nullable) {
                imm(10, -1);
                cmp(get(k, 9), 10);
                guard(SQ_JIT_A64_EQ);
            }
    }
    if(record_fields.empty() && (op == _OP_EXISTS || op == _OP_NEWSLOT || op == _OP_GET ||
       op == _OP_GETK || op == _OP_SET || op == _OP_DELETE)) {
        int recv = op == _OP_GETK ? b : a;
        if(st[recv].kind == AK_TBL) {
            mov(1, get(recv, 1));
            if(op == _OP_GETK) imm(2, bits(u.proto->_literals[a]));
            else {
                if(st[b].kind != AK_INT && !is_text(st[b].kind)) return false;
                mov(2, get(b, 2));
            }
            if(op == _OP_SET || op == _OP_NEWSLOT) mov(3, get(c, 3));
            else mov(3, 31);
            const bool byContent = (computed_keys || text_storage) &&
                                   (op == _OP_GETK || is_text(st[b].kind));
            using Storage = A64ArenaStorage;
            const void *helper;
            switch(op) {
            case _OP_SET: helper = Storage::tableHelper<_OP_SET>(byContent); break;
            case _OP_NEWSLOT: helper = Storage::tableHelper<_OP_NEWSLOT>(byContent); break;
            case _OP_EXISTS: helper = Storage::tableHelper<_OP_EXISTS>(byContent); break;
            case _OP_DELETE: helper = Storage::tableHelper<_OP_DELETE>(byContent); break;
            default: helper = Storage::tableHelper<_OP_GET>(byContent); break;
            }
            call(helper, u, ip);
            if(d == 255) return ok;
            if(op == _OP_SET || op == _OP_NEWSLOT) copy(d, c);
            else {
                ldr(9, 19, offsetof(A64ArenaStorage, tableValue));
                put(d, 9);
            }
            return ok;
        }
    }
    auto step = [&](int dst, int src) {
        if(c == 1) ok &= sqjit_a64_emit_add_imm(&code, dst, src, 1);
        else if(c == 255) ok &= sqjit_a64_emit_sub_imm(&code, dst, src, 1);
        else ok = false;
    };
    auto binary = [&](SQOpcode opcode, int dst, int x, int y, AKind left, AKind right) {
        if(left == AK_FLOAT || right == AK_FLOAT) {
            toFP(0, x, left);
            toFP(1, y, right);
            ok &= sqjit_a64_emit_fop_float(&code, opcode, 0, 0, 1);
            fromFP(dst);
        } else if(left != AK_INT || right != AK_INT) ok = false;
        else if(opcode == _OP_ADD) ok &= sqjit_a64_emit_add_reg(&code, dst, x, y);
        else if(opcode == _OP_SUB) ok &= sqjit_a64_emit_sub_reg(&code, dst, x, y);
        else if(opcode == _OP_MUL) ok &= sqjit_a64_emit_mul_reg(&code, dst, x, y);
        else if(opcode == _OP_BITW) ok &= sqjit_a64_emit_bitwise_reg(&code, c, dst, x, y);
        else {
            SQInteger divisor = sqjit_a64_precise_positive_divisor(u.proto, u.analysis, ip, a);
            if(divisor) {
                mov(9, x);
                ok &= sqjit_a64_emit_divmod_constant(&code, divisor, opcode == _OP_MOD);
                mov(dst, 9);
            } else {
                zero(y);
                guard(SQ_JIT_A64_EQ);
                if(opcode == _OP_DIV) {
                    // Includes INT64_MIN / -1, which raises in the VM.
                    imm(11, -1);
                    cmp(y, 11);
                    guard(SQ_JIT_A64_EQ);
                }
                ok &= sqjit_a64_emit_sdiv_reg(&code, 11, x, y);
                if(opcode == _OP_MOD) ok &= sqjit_a64_emit_msub_reg(&code, dst, 11, y, x);
                else mov(dst, 11);
            }
        }
    };
    switch(op) {
    case _OP_LINE: break;
    case SQJIT_OP_CELL_SET: {
        // A small private array of closures has one slot per capture and
        // element. Keep the cells in their assigned registers across updates.
        mov(9, get(a, 9));
        ok &= sqjit_a64_emit_cmp_imm(&code, 9, c);
        guard(SQ_JIT_A64_HS);
        mov(10, get(d, 10));
        for(int n = 0; n < c; ++n) {
            ok &= sqjit_a64_emit_cmp_imm(&code, 9, n);
            int old = get(b+n, 11), dst = output(b+n, 11);
            word(0x9a800000u | (old << 16) | (10 << 5) | dst); // csel dst,x10,old,eq
            put(b+n, dst);
        }
        break;
    }
    case SQJIT_OP_TOFLOAT: case SQJIT_OP_MATH:
        if(op == SQJIT_OP_TOFLOAT) toFP(0, get(a,9), st[a].kind);
        else if(!math(u, ip, sq_native_math_spec((SQNativeMathKind)c), a, b)) return false;
        if(fpRegs[d] >= 0) word(0x1e604000u | fpRegs[d]); // fmov Dd,D0
        else { fromFP(9); put(d,9); }
        break;
    case _OP_LOADINT: constant(d, sqjit_loadint_value(i)); break;
    case _OP_LOADBOOL: constant(d, a); break;
    case _OP_LOADNULLS:
        for(int n = 0; n < a; ++n) put(d+n, 31);
        break;
    case _OP_TYPEOF:
        constant(d, arena_type_name(st[a].kind == AK_PARTS));
        break;
    case _OP_DLOAD: case _OP_LOAD: {
        // A branch or private array can select between literals of different
        // lengths. Carry the actual string owned by the guarded prototype.
        // A key used only for a resolved field needs no runtime value.
        auto literal = [&](int slot, const SQObjectPtr &v) {
            if(sq_type(v) != OT_STRING || !field_key(u, ip, slot, !record_fields.empty()))
                constant(slot, bits(v));
        };
        literal(d, u.proto->_literals[a]);
        if(op == _OP_DLOAD) literal(b, u.proto->_literals[c]);
        break;
    }
    case _OP_CLOSURE:
        copy(d, ArenaUnit::capture(u.proto, a));
        break;
    case _OP_MOVE: case _OP_DMOVE:
        if(st[a].kind == AK_MIXED || optional_number(st[a])) { ldr(10,20,tag(a)); str(10,20,tag(d)); }
        copy(d, a);
        if(op == _OP_DMOVE) {
            const auto &src = st[c == d ? a : c];
            if(src.kind == AK_MIXED || optional_number(src)) { ldr(10,20,tag(c)); str(10,20,tag(b)); }
            copy(b, c);
        }
        break;
    case _OP_INCL: case _OP_PINCL: {
        int src = get(a, 9);
        if(op == _OP_PINCL && d != 255) put(d, src);
        step(src, src);
        put(a, src);
        break;
    }
    case _OP_NEG: case _OP_BWNOT: {
        if(st[a].kind == AK_FLOAT) {
            int dst = fpRegs[d] < 0 ? 0 : fpRegs[d];
            ok &= sqjit_a64_emit_fneg_float(&code, dst, number(a, 0, AK_FLOAT));
            if(dst == 0) { fromFP(9); put(d, 9); }
        } else {
            int src = get(a, 9);
            word((op == _OP_NEG ? 0xcb0003e9u : 0xaa2003e9u) | (src << 16));
            put(d, 9);
        }
        break;
    }
    case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD: case _OP_BITW: {
        if(op == _OP_ADD && is_text(st[b].kind) && is_text(st[a].kind)) {
            mov(1, get(b, 1));
            mov(2, get(a, 2));
            call((const void *)arena_text_concat, u, ip);
            put(d, 0);
            break;
        }
        if(st[b].kind == AK_MIXED || st[a].kind == AK_MIXED) return mixedBinary(op,d,b,a,st);
        if(optional_fields) for(int k : {b,a}) if(optional_number(st[k])) {
            ldr(9, 20, tag(k));
            ok &= sqjit_a64_emit_cmp_imm(&code, 9, AK_FLOAT);
            guard(SQ_JIT_A64_NE);
        }
        if(st[b].kind == AK_FLOAT || st[a].kind == AK_FLOAT) {
            int x = number(b, 0, st[b].kind), y = number(a, 1, st[a].kind);
            int dst = fpRegs[d] < 0 ? 0 : fpRegs[d];
            ok &= sqjit_a64_emit_fop_float(&code, op, dst, x, y);
            if(dst == 0) { fromFP(9); put(d, 9); }
            break;
        }
        int x = get(b, 9), y = get(a, 10);
        binary(op, output(d), x, y, st[b].kind, st[a].kind);
        put(d, output(d));
        break;
    }
    case _OP_THROW:
        // Always replay a throw. CMP X31, #0 would compare SP, not XZR.
        guard();
        break;
    case _OP_JMP: branch(ip+1+a); break;
    case _OP_JZ:
        truth(d, st[d].kind);
        branch(ip+1+a, SQ_JIT_A64_EQ);
        break;
    case _OP_NOT:
        truth(a, st[a].kind);
        ok &= sqjit_a64_emit_cset(&code, 9, SQ_JIT_A64_EQ);
        put(d, 9);
        break;
    case _OP_AND: case _OP_OR: {
        truth(b, st[b].kind);
        int skip = op == _OP_AND ? SQ_JIT_A64_NE : SQ_JIT_A64_EQ;
        auto fallthrough = jump(skip);
        put(d, get(b, 9));
        branch(ip+1+a);
        bind(fallthrough, skip);
        break;
    }
    case _OP_CMP: case _OP_JCMP: case _OP_EQ: case _OP_NE: {
        bool eq = op == _OP_EQ || op == _OP_NE;
        int rhs = op == _OP_JCMP ? d : a;
        AKind lk = st[b].kind, rk;
        if(eq && c) {
            const auto &v = u.proto->_literals[a];
            rk = sq_type(v) == OT_INTEGER ? AK_INT : sq_type(v) == OT_FLOAT ? AK_FLOAT :
                 sq_type(v) == OT_BOOL ? AK_BOOL : sq_type(v) == OT_NULL ? AK_NULL : sq_type(v) == OT_STRING ? AK_STR_LIT : AK_CONFLICT;
            imm(10, bits(v));
        } else rk = st[rhs].kind;
        unsigned cc = op == _OP_NE ? SQ_JIT_A64_EQ : SQ_JIT_A64_NE;
        if(eq && view_null_test(lk, rk)) {
            zero(get(lk == AK_NULL ? rhs : b, 9));
        } else if(eq && is_text(lk) && is_text(rk)) {
            mov(1, get(b, 1));
            mov(2, c ? 10 : get(rhs, 2));
            call((const void *)arena_text_equal, u, ip, CallKind::Value);
            zero(0);
            cc ^= 1;
        } else if(eq && ((lk == AK_INT && rk == AK_NULL) || (lk == AK_NULL && rk == AK_INT))) {
            int slot = lk == AK_INT ? b : rhs;
            if((lk != AK_INT && c) || !st[slot].nullable) {
                constant(d, op == _OP_NE);
                break;
            }
            imm(10, -1);
            cmp(get(slot, 9), 10);
        } else if(eq && (lk == AK_MIXED || rk == AK_MIXED || optional_number(st[b]) || (!c && optional_number(st[rhs])))) {
            if(lk != AK_NULL && rk != AK_NULL) return false;
            ldr(9, 20, tag(lk == AK_NULL ? rhs : b));
            ok &= sqjit_a64_emit_cmp_imm(&code, 9, AK_NULL);
        } else if(lk == AK_FLOAT || rk == AK_FLOAT) {
            int left = number(b, 0, lk), right = 1;
            if(eq && c) toFP(1, 10, rk);
            else right = number(rhs, 1, rk);
            if(eq) ok &= sqjit_a64_emit_fcmp_float(&code, left, right);
            else if(lk == rk) ok &= sqjit_a64_emit_float_compare(&code, (CmpOP)c, &cc, left, right);
            else {
                ok &= sqjit_a64_emit_fcmp_float(&code, left, right);
                if(c != CMP_L && c != CMP_LE && c != CMP_G && c != CMP_GE) return false;
                cc = c == CMP_L ? SQ_JIT_A64_PL : c == CMP_GE ? SQ_JIT_A64_MI :
                     c == CMP_LE ? SQ_JIT_A64_HI : SQ_JIT_A64_LS;
            }
        } else {
            if(eq) {
                if(!((lk == rk && (lk == AK_INT || lk == AK_BOOL)) ||
                    ((lk == AK_NULL || handle(lk)) &&
                     (rk == AK_NULL || handle(rk))))) return false;
            } else if(lk != AK_INT || rk != AK_INT || !sqjit_a64_cmp_false_cond((CmpOP)c, &cc)) return false;
            int left = get(b, 9);
            cmp(left, eq && c ? 10 : get(rhs, 10));
        }
        if(op == _OP_JCMP) branch(ip+1+a, cc);
        else {
            ok &= sqjit_a64_emit_cset(&code, 9, cc ^ 1);
            put(d, 9);
        }
        break;
    }
    case _OP_CLONE:
        imm(1, st[a].ref_id);
        mov(2, get(a, 2));
        call((const void *)arena_fixed, u, ip);
        put(d, 0);
        break;
    case _OP_NEWOBJ:
        if(u.offsets.count(ip)) {
            imm(1, u.offsets.at(ip));
            mov(2, 31);
            call((const void *)arena_fixed, u, ip);
            put(d, 0);
        } else if(c == NOT_ARRAY) create(u, ip, d, -1);
        else if(c == NOT_TABLE && record_fields.empty()) {
            if(recycleTable(u,ip)) {
                imm(1, u.tbl_site_at[ip]);
                call(text_storage ? (const void *)arena_fresh_table<true> :
                                    (const void *)arena_fresh_table<false>, u, ip);
            } else call((const void *)A64ArenaStorage::makeTable, u, ip);
            put(d, 0);
        } else if(c == NOT_TABLE) {
            objectStorage(u, ip, 1 + (int)record_fields.size());
            str(31, 0, 0);
            put(d, 0);
        } else return false;
        break;
    case _OP_APPENDARRAY:
        if(st[d].kind == AK_FIXED) {
            int ptr = get(d, 9);
            if(b == AAT_STACK) str(get(a, 10), ptr, u.offsets.at(ip)*8);
            else { imm(10, (SQInt32)a); str(10, ptr, u.offsets.at(ip)*8); }
            break;
        }
        mov(1, array(u, ip, d));
        if(b == AAT_STACK) mov(2, get(a, 2));
        else if(b == AAT_LITERAL) imm(2, bits(u.proto->_literals[a]));
        else imm(2, (SQInt32)a);
        append(u, ip, 255);
        break;
    case _OP_POSTFOREACH: break;
    case _OP_FOREACH: {
        const bool parts = st[d].kind == AK_PARTS;
        if(!parts && st[d].kind != AK_ARR) return false;
        int ptr = parts ? get(d, 9) : array(u, ip, d);
        int cursor = get(b+2, 10);
        ldr(11, ptr, parts ? offsetof(ArenaParts,length) : offsetof(SQJitArenaArr,len));
        cmp(cursor, 11);
        branch(u.analysis.facts[ip].target, SQ_JIT_A64_HS);
        ldr(11, ptr, parts ? offsetof(ArenaParts,items) : offsetof(SQJitArenaArr,data));
        static_assert(sizeof(ArenaString) == 16, "string view stride");
        if(parts) word(0x8b001169u | (cursor << 16)); // add x9,x11,cursor,lsl #4
        else word(0xf8607969u | (cursor << 16)); // ldr x9,[x11,cursor,lsl #3]
        put(b+1, 9);
        put(b, cursor);
        ok &= sqjit_a64_emit_add_imm(&code, 9, cursor, 1);
        put(b+2, 9);
        break;
    }
    case _OP_GETBASE: put(d, 31); break;
    case _OP_GETOUTER: {
        int index = inputIndex(a);
        if(index < 0 || slotBase) return false;
        ldr(output(d), 20, (A64ArenaArtifact::InputBase + index)*8);
        put(d, output(d));
        break;
    }
    case _OP_PREPCALLK: case _OP_PREPCALL:
        if(st[b].kind == AK_ARR) put(c, array(u, ip, b));
        else if(st[b].kind == AK_TBL && op == _OP_PREPCALLK && table_length) {
            mov(1, get(b, 1));
            imm(2, bits(u.proto->_literals[a]));
            call((computed_keys || text_storage) ? (const void *)A64ArenaStorage::prepareLength<true> :
                 (const void *)A64ArenaStorage::prepareLength<false>, u, ip);
            copy(c, b);
        } else if(st[b].kind == AK_ROOT) put(c, 31);
        else if(st[b].kind == AK_INT || st[b].kind == AK_FLOAT || st[b].kind == AK_OBJ ||
                is_text(st[b].kind) || st[b].kind == AK_PARTS) {
            int receiver = get(b, 9);
            if(st[b].nullable) { zero(receiver); guard(SQ_JIT_A64_EQ); }
            put(c, receiver);
        }
        else return false;
        // Call target and receiver have already been resolved by the plan.
        put(d, 31);
        break;
    case _OP_TAILCALL: case _OP_CALL:
        if(st[a].kind != AK_PREP_ARRAY_CTOR && st[a].kind != AK_PREP_ARR) return invoke(u, ip);
        if(op == _OP_TAILCALL) return false;
        if(st[a].kind == AK_PREP_ARRAY_CTOR) create(u, ip, d, b);
        else if(st[a].kind == AK_PREP_ARR) {
            int ptr = array(u, ip, b);
            if(st[a].ref_id == 0) {
                mov(1, ptr);
                mov(2, get(b+1, 2));
                append(u, ip, d);
            } else if(st[a].ref_id == 1) {
                if(d != 255) { ldr(10, ptr, offsetof(SQJitArenaArr,len)); put(d, 10); }
            } else if(st[a].ref_id == 2) {
                const auto &fn = st[b+1];
                if(fn.kind != AK_FUNC_REF || (size_t)fn.ref_id >= units.size()) return false;
                mov(1, ptr);
                if(!comparator(units[fn.ref_id])) return false;
                call((const void *)arena_sort, u, ip);
                if(d != 255) put(d, 0);
            } else if(st[a].ref_id == 4) {
                cachedArray = -1;
                str(31, ptr, offsetof(SQJitArenaArr,len));
                if(d != 255) put(d, ptr);
            } else if(st[a].ref_id == 3) {
                ldr(10, ptr, offsetof(SQJitArenaArr,len));
                zero(10);
                guard(SQ_JIT_A64_EQ);
                ok &= sqjit_a64_emit_sub_imm(&code, 10, 10, 1);
                str(10, ptr, offsetof(SQJitArenaArr,len));
                if(d != 255) {
                    ldr(11, ptr, offsetof(SQJitArenaArr,data));
                    word(0xf86a7969u); // ldr x9, [x11, x10, lsl #3]
                    put(d, 9);
                }
            } else return false;
        } else return false;
        break;
    case _OP_EXISTS: case _OP_NEWSLOT:
        if(st[a].kind == AK_SET && op == _OP_EXISTS) {
            mov(1, get(a, 1));
            mov(2, get(b, 2));
            call((const void *)arena_contains, u, ip, CallKind::Value);
            put(d, 0);
            break;
        }
        if(st[a].kind != AK_TBL) return false;
        return field(u, ip, a, st[b].str_lit);
    case _OP_GET: case _OP_GETK: case _OP_SET: {
        int receiver = op == _OP_GETK ? b : a;
        if(st[receiver].kind == AK_INPUT || (st[receiver].kind == AK_SET && op == _OP_GETK)) {
            const bool captured = st[receiver].kind == AK_SET;
            const auto key = op == _OP_GETK ? u.proto->_literals[a] : SQObjectPtr(st[b].str_lit);
            int index = inputIndex(captured ? u.proto->_instructions[ip-1]._arg1 : receiver, key, captured);
            if(index < 0 || slotBase) return false;
            ldr(output(d), 20, (A64ArenaArtifact::InputBase + index)*8);
            put(d, output(d));
            break;
        }
        if(st[receiver].kind == AK_OBJ || st[receiver].kind == AK_TBL) {
            SQString *key = op == _OP_GETK ? _string(u.proto->_literals[a]) : st[b].str_lit;
            return field(u, ip, receiver, key);
        }
        // Root functions and base methods are resolved and guarded by the plan.
        if((op == _OP_GETK && st[b].kind == AK_BASE) ||
           (op != _OP_SET && st[receiver].kind == AK_ROOT)) { put(d, 31); break; }
        if(st[receiver].kind == AK_FIXED) {
            if(op != _OP_GET) return false;
            ldr(10, get(receiver, 9), u.offsets.at(ip)*8);
            put(d, 10);
            break;
        }
        if(st[receiver].kind == AK_ROW) {
            const int slot = st[receiver].ref_id;
            if(op != _OP_GETK || (size_t)slot >= inputs.size()) return false;
            int column = inputs[slot].column(u.proto->_literals[a]);
            if(column < 0) return false;
            ldr(9, get(receiver, 9), offsetof(ArenaParts, rows));
            ldr(10, 9, column * sizeof(ArenaParts));
            put(d, 10);
            break;
        }
        if(st[receiver].kind == AK_PARTS || st[receiver].kind == AK_ROWS) {
            if(op == _OP_SET) return false;
            const int parts = get(receiver, 9);
            if(st[receiver].nullable) { zero(parts); guard(SQ_JIT_A64_EQ); }
            if(op == _OP_GETK) imm(10, _integer(u.proto->_literals[a]));
            const int index = op == _OP_GETK ? 10 : get(b, 10);
            ldr(11, parts, offsetof(ArenaParts, length));
            cmp(index, 11);
            guard(SQ_JIT_A64_HS);
            ldr(11, parts, offsetof(ArenaParts, items));
            static_assert(sizeof(ArenaString) == 16, "string view stride");
            word(0x8b001169u | (index << 16)); // add x9,x11,index,lsl #4
            put(d, 9);
            break;
        }
        if(op == _OP_GET && is_text(st[a].kind)) {
            if(sizeof(SQChar) != 1 || st[a].nullable) return false;
            const int index = get(b, 10);
            const auto *literal = st[a].str_lit;
            int text = -1;
            if(literal) imm(11, literal->_len);
            else {
                text = get(a, 9);
                ldr(11, text, offsetof(ArenaString, length));
            }
            // Negative indices have VM wraparound semantics. An unsigned
            // comparison sends them and out-of-bounds indices to replay.
            cmp(index, 11);
            guard(SQ_JIT_A64_HS);
            if(literal) imm(11, (SQInteger)(intptr_t)literal->_val);
            else ldr(11, text, offsetof(ArenaString, bytes));
            word(0x38606969u | (index << 16)); // ldrb w9, [x11, index]
            put(d, 9);
            break;
        }
        int index = op == _OP_GETK ? checkedIndex(u, ip, b, a, true) : checkedIndex(u, ip, a, b);
        // Mixed arrays require an unambiguous allocation site. Analyze
        // rejects joins of different array sites before we emit an access.
        const auto sites = st[receiver].mask;
        if(mixed_values && (!sites || (sites & (sites-1)))) return false;
        if(mixed_values && arr_elem_types[__builtin_ctz(sites)].kind == AK_MIXED) {
            // Address first, since a read or assignment may overwrite the index.
            ok &= sqjit_a64_emit_add_reg_lsl(&code, 11, 16, index, 4);
            if(op == _OP_SET) {
                if(st[c].kind == AK_MIXED) ldr(10,20,tag(c));
                else imm(10,st[c].kind);
                int src = get(c,9);
                word(0xa9002960u | src); // stp Xsrc,X10,[X11]
                if(d != 255) {
                    put(d,src);
                    str(10,20,tag(d));
                }
            } else {
                word(0xa9402969u); // ldp X9,X10,[X11]
                put(d,9);
                str(10,20,tag(d));
            }
            break;
        }
        // LDR/STR with a scaled register index into the data buffer.
        if(op == _OP_SET) {
            if(fpRegs[c] >= 0) word(0xfc207a00u | (index << 16) | fpRegs[c]);
            else word(0xf8207a00u | (index << 16) | get(c, 9));
            if(d != 255) put(d, get(c, 9));
        } else if(fpRegs[d] >= 0) word(0xfc607a00u | (index << 16) | fpRegs[d]);
        else {
            word(0xf8607a00u | (index << 16) | output(d));
            put(d, output(d));
        }
        break;
    }
    case _OP_INC: case _OP_PINC: case _OP_COMPARITH: {
        bool inc = op != _OP_COMPARITH;
        int recv = inc ? a : (uint32_t)a >> 16;
        if(st[recv].kind == AK_OBJ || st[recv].kind == AK_TBL)
            return field(u, ip, recv, st[b].str_lit);
        if(st[recv].kind == AK_FIXED) {
            int ptr = get(recv, 11);
            ok &= sqjit_a64_emit_add_imm(&code, 11, ptr, u.offsets.at(ip)*8);
        } else {
            int index = checkedIndex(u, ip, recv, b);
            ok &= sqjit_a64_emit_add_reg_lsl(&code, 11, 16, index, 3);
        }
        ldr(9, 11, 0);
        if(inc) step(10, 9);
        else {
            int rhs = a & 0xffff;
            binary(c == '+' ? _OP_ADD : c == '-' ? _OP_SUB : _OP_MUL,
                   10, 9, get(rhs, 10), st[rhs].kind, st[rhs].kind);
        }
        str(10, 11, 0);
        if(d != 255) put(d, op == _OP_PINC ? 9 : 10);
        break;
    }
    case _OP_RETURN:
        if(!slotBase && (d == 255 || st[a].kind != root_ret)) return false;
        finish(d == 255 ? 31 : get(a, 9));
        break;
    default: return false;
    }
    return ok;
}

// The comparator is entered from the heap sort helper. It has its own
// return address and guard exit. A miss discards the private array and
// replays the outer function, never jumping out of a C++ stack frame.
bool A64ArenaCompiler::comparator(const ArenaUnit &u)
{
    const auto *p = u.proto;
    const int pool[] = {4,5,6,7,8,12,13,14,15};
    if(p->_nparameters != 3 || p->_stacksize > (SQInteger)(sizeof(pool)/sizeof(*pool)) ||
       u.analysis.live_in[0].test(0) || u.ret_type.kind != AK_INT || u.ret_type.nullable ||
       optional_fields || mixed_values || mixed_members || !u.promotions.empty()) return false;
    for(int ip = 0; ip < p->_ninstructions; ++ip) {
        if(u.state[ip].empty()) continue;
        const auto &i = p->_instructions[ip];
        switch(i.op) {
        case _OP_LINE: case _OP_LOADINT: case _OP_LOADBOOL: case _OP_LOADNULLS:
        case _OP_LOAD: case _OP_DLOAD: case _OP_MOVE: case _OP_DMOVE:
        case _OP_NEG: case _OP_ADD: case _OP_SUB: case _OP_MUL:
        case _OP_JZ: case _OP_JCMP: case _OP_JMP: case _OP_CMP:
        case _OP_EQ: case _OP_NE: case _OP_NOT: case _OP_RETURN:
            break;
        case _OP_GETK: case _OP_GET: {
            auto kind = u.state[ip][i.op == _OP_GETK ? i._arg2 : i._arg1].kind;
            if(kind != AK_OBJ && !(kind == AK_TBL && !record_fields.empty())) return false;
            break;
        }
        default: return false;
        }
        for(int k = 0; k < p->_stacksize; ++k)
            if(u.analysis.facts[ip].reads.test(k) && is_text(u.state[ip][k].kind)) return false;
    }
    // All locals fit in volatile registers. No spills, storage access or
    // helper calls are permitted inside this separate leaf function.
    word(0x10000042u); // adr x2, .+8
    const auto skip = jump(-1);
    const auto firstGuard = failures.size();
    auto callerRegs = std::move(regs), callerFP = std::move(fpRegs);
    const int callerBase = slotBase;
    slotBase = 1;
    regs.assign(pool, pool + p->_stacksize);
    fpRegs.assign(p->_stacksize, -1);
    put(1, 0);
    put(2, 1);
    if(!body(u)) return false;
    regs = std::move(callerRegs);
    fpRegs = std::move(callerFP);
    slotBase = callerBase;
    mov(1, 31);
    word(0xd65f03c0u); // ret
    if(failures.size() > firstGuard) {
        for(size_t k = firstGuard; k < failures.size(); ++k)
            bind(failures[k].patch_offset, failures[k].conditional ? failures[k].cond : -1);
        failures.resize(firstGuard);
        mov(0, 31);
        imm(1, 1);
        word(0xd65f03c0u);
    }
    bind(skip, -1);
    return ok;
}

// If two short integer expressions define the same live value, compute
// both and select the result. Only speculate operations with no guards,
// side effects or exceptions. X16 and X17 are outside the allocator pool.
int A64ArenaCompiler::integerSelect(const ArenaUnit &u, int ip)
{
    const auto &a = u.analysis;
    const auto *ops = u.proto->_instructions;
    const int cond = ops[ip]._arg0;
    const auto &test = u.state[ip][cond];
    if((test.kind != AK_BOOL && test.kind != AK_INT) || test.nullable ||
       !u.promotions.empty() || text_methods) return -1;
    const int other = a.facts[ip].target;
    if(other < ip+3 || other >= u.proto->_ninstructions || ops[other-1].op != _OP_JMP) return -1;
    const int join = a.facts[other-1].target;
    if(join <= other || join >= u.proto->_ninstructions || join-ip > 14 || u.state[join].empty()) return -1;
    SQSlotSet yes, no;
    for(int at = ip+1; at < join; ++at) {
        if(at == other-1) continue;
        const auto &op = ops[at];
        const auto &st = u.state[at];
        if(st.empty()) return -1;
        auto integer = [&](int k) { return st[k].kind == AK_INT && !st[k].nullable; };
        switch(op.op) {
        case _OP_LOADINT: case _OP_LINE: break;
        case _OP_LOAD:
            if(sq_type(u.proto->_literals[op._arg1]) != OT_INTEGER) return -1;
            break;
        case _OP_MOVE: case _OP_NEG: case _OP_BWNOT:
            if(!integer(op._arg1)) return -1;
            break;
        case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_BITW:
            if(!integer(op._arg1) || !integer(op._arg2)) return -1;
            break;
        default: return -1;
        }
        (at < other ? yes : no) |= a.facts[at].writes;
    }
    const auto result = yes & a.live_in[join];
    if(result.count() != 1 || result != (no & a.live_in[join]) ||
       (yes & ~result & a.live_in[other]).any()) return -1;
    for(int at = 0; at < u.proto->_ninstructions; ++at) {
        auto target = a.facts[at].target;
        if(at != ip && target > ip && target < join) return -1;
    }
    int slot = 0;
    while(!result.test(slot)) ++slot;
    const int dst = regs[slot];
    if(dst < 0 || u.state[join][slot].kind != AK_INT) return -1;
    const bool single = other == ip+3 && join == other+1;
    // Materialize a 0/1 result directly from the condition flags.
    if(single && ops[ip+1].op == _OP_LOADINT && ops[other].op == _OP_LOADINT) {
        const auto yesValue = ops[ip+1]._arg1, noValue = ops[other]._arg1;
        if((yesValue == 1 && noValue == 0) || (yesValue == 0 && noValue == 1)) {
            truth(cond, test.kind);
            ok &= sqjit_a64_emit_cset(&code, dst, yesValue ? SQ_JIT_A64_NE : SQ_JIT_A64_EQ);
            return join;
        }
    }
    auto select = [&](int left, int right) {
        word(0x9a800000u | (right << 16) | (SQ_JIT_A64_NE << 12) | (left << 5) | dst);
    };
    // A pair of copies can select directly from the source registers.
    if(single && ops[ip+1].op == _OP_MOVE && ops[other].op == _OP_MOVE) {
        truth(cond, test.kind);
        int left = get(ops[ip+1]._arg1, 9);
        select(left, get(ops[other]._arg1, 10));
        return join;
    }
    mov(17, get(cond, 17));
    // The false expression must still see the original input, including
    // when the destination appears on both sides of an assignment.
    if(a.live_in[ip+1].test(slot)) mov(16, dst);
    regs[slot] = 16;
    for(int at = ip+1; at < other-1; ++at) ok &= emit(u, at);
    regs[slot] = dst;
    for(int at = other; at < join; ++at) ok &= emit(u, at);
    zero(17);
    select(16, dst);
    return join;
}

bool A64ArenaCompiler::body(const ArenaUnit &u)
{
    auto *p = u.proto;
    if((budget -= p->_ninstructions) < 0 || slotBase + p->_stacksize >= 512) return false;
    const auto first = branches.size();
    const auto checkpoint = text_checkpoint(u);
    std::vector<SQInteger> labels(p->_ninstructions, -1);
    cachedArray = -1;
    for(int ip = 0; ip < p->_ninstructions; ++ip) {
        if(u.state[ip].empty()) continue;
        // The prefix is the only entry. Branches to the header restore
        // the cursor without overwriting the saved position.
        if(!slotBase && ip == rewindHeader) {
            ldr(9, 19, offsetof(A64ArenaStorage, next));
            str(9, 19, offsetof(A64ArenaStorage, mark));
        }
        labels[ip] = code.size;
        if(ip == checkpoint) call((const void *)arena_text_iteration, u, ip, CallKind::Value);
        if(!slotBase && ip == rewindHeader) {
            ldr(9, 19, offsetof(A64ArenaStorage, mark));
            str(9, 19, offsetof(A64ArenaStorage, next));
        }
        if(u.analysis.leaders[ip]) cachedArray = -1;
        if(p->_instructions[ip].op == _OP_JZ && !slotBase && units.size() == 1) {
            const int join = integerSelect(u, ip);
            if(!ok) return false;
            if(join >= 0) {
                ip = join-1;
                continue;
            }
        }
        auto promote = [&]() {
            auto edge = u.promotions.find(ip);
            if(edge != u.promotions.end())
                for(auto &def : edge->second) setTag(def.first, def.second);
        };
        const bool branch = u.analysis.facts[ip].target >= 0;
        if((optional_fields || mixed_values) && branch) promote();
        const bool outer = repeated;
        if(!outer && (p->_instructions[ip].op == _OP_CALL || p->_instructions[ip].op == _OP_TAILCALL ||
                      p->_instructions[ip].op == _OP_NEWOBJ)) {
            for(int j = ip; j < p->_ninstructions; ++j) {
                int target = u.analysis.facts[j].target;
                if(target >= 0 && target <= ip) { repeated = true; break; }
            }
        }
        if(!emit(u, ip)) return false;
        repeated = outer;
        if((optional_fields || mixed_values) && !branch) promote();
        if(cachedArray >= 0 && (u.analysis.facts[ip].writes.test(cachedArray) ||
                               p->_instructions[ip].op == _OP_CALL)) cachedArray = -1;
    }
    // A return inside an inlined method jumps to its caller's continuation.
    // Guard failures always branch directly to the shared physical epilogue.
    for(size_t i = first; i < branches.size(); ++i) {
        const auto &b = branches[i];
        if(b.target_ip >= p->_ninstructions || (b.target_ip < 0 && b.target_ip != -2)) return false;
        auto dest = b.target_ip == -2 ? code.size : labels[b.target_ip];
        if(dest < 0 || !sqjit_a64_patch_branch(&code, b.patch_offset, dest, b.conditional, b.cond))
            return false;
    }
    branches.resize(first);
    cachedArray = -1;
    return ok;
}

// The scalar entry passes no arena. Only accept a complete reduction to
// local registers, branches and arithmetic. In particular a leftover call,
// indexed operation or allocation must go through the full arena checks.
static bool sqjit_a64_scalar_body(const SQFunctionProto *p, bool lowered = false)
{
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        switch(p->_instructions[ip].op) {
        case SQJIT_OP_CELL_SET: case SQJIT_OP_TOFLOAT: case SQJIT_OP_MATH:
            if(!lowered) return false;
            break;
        case _OP_LINE: case _OP_LOADINT: case _OP_LOADBOOL: case _OP_LOADNULLS:
        case _OP_LOAD: case _OP_DLOAD: case _OP_MOVE: case _OP_DMOVE:
        case _OP_INCL: case _OP_PINCL: case _OP_NEG: case _OP_BWNOT: case _OP_BITW:
        case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD:
        case _OP_JMP: case _OP_JZ: case _OP_NOT: case _OP_AND: case _OP_OR:
        case _OP_CMP: case _OP_JCMP: case _OP_EQ: case _OP_NE: case _OP_RETURN:
            break;
        default: return false;
        }
    }
    return true;
}

bool A64ArenaCompiler::build(SQFunctionProto *p, SQObjectPtr *stack, SQClosure *cl, SQJitNative *native,
                             SQJitCompileAttempt &analysis, SQFunctionProto *original, bool scalarCalls)
{
    // Inlining may introduce private arrays, for example for varargs.
    // Such a body must pass the ordinary container analysis and use storage.
    const bool scalar = scalarCalls || sqjit_a64_scalar_body(p, original != nullptr);
    if(!Analyze(p, stack, cl, native, analysis, scalar, /*extended_records=*/true,
                /*tag_members=*/true, /*project_inputs=*/!scalar && !original)) return false;
    p = units.front().proto;
    // A slice may cross private method boundaries. text_checkpoint()
    // disables scratch reuse whenever a second frame or class is present.
    if((text_methods || text_storage) && (scalar || sizeof(SQChar) != 1)) return false;
    if((units.size() != 1 || !classes.empty()) && (text_methods & ~(1u << TEXT_SLICE))) return false;
    for(const auto &v : arr_elem_types) {
        if(v.kind == AK_ARR) nested = true;
        else if(v.kind != AK_FIXED && v.kind != AK_OBJ && v.kind != AK_TBL && v.kind != AK_INT && v.kind != AK_FLOAT && v.kind != AK_BOOL &&
                v.kind != AK_NULL && v.kind != AK_MIXED && !is_text(v.kind) && v.kind != AK_UNSET) return false;
    }
    if(scalar || original)
        for(const auto &arg : root_args) if(arg.kind == AK_VIEW) return false;
    if(arrayStages) {
        // The fused loop begins with a length lookup on the original
        // receiver. Only a private array with standard methods is eligible.
        if(reductionStart < 0 || reductionStart >= p->_ninstructions ||
           units[0].state[reductionStart].empty() || !(arr_del_flags & 2) ||
           units[0].state[reductionStart][p->_instructions[reductionStart]._arg2].kind != AK_ARR ||
           !array_methods_match(p->_sharedstate, arrayStages)) return false;
    }
    const int reserve = planCalls();
    if(reserve >= 512 || (recursive && (optional_fields || mixed_values || mixed_members))) return false;
    // A scalar caller can reach an allocating helper. Only a closed
    // recursive graph or a single frame with guarded numeric calls can
    // omit storage. Neither may have an allocation site.
    const bool numeric = units.size() == 1 && !num_bindings.empty();
    if(scalarCalls && ((!recursive && !numeric) || !classes.empty() || !arr_elem_types.empty() ||
                       !tbl_val_types.empty() || sq_type(array_constructor) != OT_NULL)) return false;
    if(!scalar) {
        find_initializers();
        bool escapes;
        const auto head = object_lifetime_header(escapes, nullptr);
        if(head >= 0 && !escapes) rewindHeader = head;
    }
    const auto &u = units.front();
    allocate(u);

    const int frameBytes = 48 + ((savedFP+1) & ~1)*8;
    if(!sqjit_a64_emit_prologue(&code, frameBytes)) return false;
    for(int k = 0; k < savedFP; ++k) ok &= sqjit_a64_emit_str_float(&code, 8+k, 31, 48+k*8);
    for(int r = 23; r <= 28; ++r) str(r, 31, (r-23)*8);
    if(recursive) ok &= sqjit_a64_emit_add_imm(&code, 28, 20, (512-reserve)*8);
    for(int k = 1; k < p->_nparameters; ++k) {
        if(mixed_values && u.state[0][k].kind == AK_MIXED) setTag(k,root_args[k].kind);
        if(regs[k] >= 0) ldr(regs[k], 20, offset(k));
        if(fpRegs[k] >= 0) ok &= sqjit_a64_emit_ldr_float(&code, fpRegs[k], 20, offset(k));
    }
    if(scalar && !original && !scalarCalls) cacheLiterals(u);
    if(!body(u)) return false;
    auto success = jump(-1);
    SQInteger fail = code.size;
    auto restore = [&](int result) {
        for(int k = 0; k < savedFP; ++k) ok &= sqjit_a64_emit_ldr_float(&code, 8+k, 31, 48+k*8);
        for(int r = 23; r <= 28; ++r) ldr(r, 31, (r-23)*8);
        ok &= sqjit_a64_emit_epilogue(&code, frameBytes, result);
    };
    restore(0);
    bind(success, -1);
    restore(1);
    if(!ok || !emitCallees()) return false;
    for(auto &b : failures)
        if(!sqjit_a64_patch_branch(&code, b.patch_offset, fail, b.conditional, b.cond)) return false;

    std::unique_ptr<A64ArenaArtifact> a(new A64ArenaArtifact);
    if(!a->body.Install(code.bytes, code.size)) return false;
    a->delegates = arr_del_flags;
    a->arrayStages = arrayStages;
    a->fixedWords = fixedWords;
    a->scalar = scalar;
    a->records = !record_fields.empty();
    a->inputs = std::move(inputs);
    a->split_key = split_key;
    a->text_methods = text_methods;
    if(text_methods && !a->text_matches(p->_sharedstate, stack[0])) return false;
    a->literals.swap(literals);
    a->tables = !tbl_val_types.empty();
    a->stringLength = string_length;
    a->tableLength = table_length;
    if(original) {
        // Synthetic dispatch comparisons do not overwrite the VM temporary.
        // Require an unconditional write in the original entry block.
        a->writesTemp = false;
        for(SQInteger ip = 0; ip < original->_ninstructions; ++ip) {
            const auto &i = original->_instructions[ip];
            if(i.op == _OP_JCMP || (i.op == _OP_PREPCALLK && !i._arg2)) {
                a->writesTemp = true;
                break;
            }
            SQInteger target;
            if(!sq_bytecode_fallthrough(i) || sq_bytecode_branch_target(i, ip, target)) break;
        }
    } else if(!analyzeTemporary(a->writesTemp)) return false;
    a->floating = uses_float;
    for(auto &ci : classes) a->classes.push_back(std::move(ci.binding));
    for(auto &base : base_bindings) a->classes.push_back(std::move(base.second));
    a->functions = std::move(func_bindings);
    a->numbers = std::move(num_bindings);
    a->arrayConstructor = array_constructor;
    a->usesReceiver = original || units.size() != 1 || !a->classes.empty() || !a->numbers.empty() ||
        !a->functions.empty() || (a->text_methods & (1u << TEXT_SPLIT)) || sq_type(a->arrayConstructor) != OT_NULL;
    if(!a->usesReceiver && !ignoresReceiver()) a->usesReceiver = true;
    for(int k = 1; k < p->_nparameters; ++k) a->parameters[k] = sq_type(stack[k]);
    a->result = root_ret == AK_FLOAT ? OT_FLOAT : root_ret == AK_BOOL ? OT_BOOL : OT_INTEGER;
    SQJitA64Buffer stub = {};
    if(!sqjit_a64_emit_mov_imm_x(&stub, 3, (SQInteger)(intptr_t)a.get()) ||
       !sqjit_a64_emit_mov_imm_x(&stub, 16, (SQInteger)(intptr_t)A64ArenaArtifact::run) ||
       !sqjit_a64_emit_u32(&stub, 0xd61f0200u) || // br x16
       !a->entry.Install(stub.bytes, stub.size)) return false;
    void *entry = a->entry.Entry();
    native->_code.SetExternal(entry, a.release(), [](void *v) { delete static_cast<A64ArenaArtifact *>(v); });
    native->_stack_live_slots = native->_stack_storage_slots = p->_nparameters;
    return true;
}
bool A64ArenaArtifact::text_matches(SQSharedState *ss, const SQObjectPtr &root) const
{
    return arena_text_methods_match<A64ArenaCompiler>(ss, root, text_methods, split_key);
}

} // namespace

enum class A64PrivateKind { None, Container, Scalar, Local, Math };

static A64PrivateKind sqjit_a64_private_kind(SQFunctionProto *p, SQObjectPtr *stack)
{
    if(!p || !stack || sizeof(SQFloat) != 8 || sizeof(SQInteger) != 8 ||
       p->_stacksize > 128 || p->_ninstructions > 512)
        return A64PrivateKind::None;
    if(sq_type(stack[0]) != OT_TABLE && sq_type(stack[0]) != OT_ARRAY &&
       !(sq_type(stack[0]) == OT_INSTANCE && SQJitArenaInput::hasArrayArgument(p, stack)))
        return A64PrivateKind::None;
    auto kind = A64PrivateKind::None;
    bool comparison = false, shortCircuit = false, math = false, captured_use = false, walks = false;
    int loops = 0;
    for(int ip = 0; ip < p->_ninstructions; ++ip) {
        auto &i = p->_instructions[ip];
        if(p->_noutervalues && (i.op == _OP_CALL || i.op == _OP_EXISTS)) captured_use = true;
        if(i.op == _OP_FOREACH) walks = true;
        if(i.op == _OP_CMP) comparison = true;
        if(i.op == _OP_JMP && i._arg1 < 0) ++loops;
        if(i.op == _OP_AND || i.op == _OP_OR) shortCircuit = true;
        if(i.op == _OP_NEWOBJ && (i._arg3 == NOT_ARRAY || i._arg3 == NOT_TABLE))
            return A64PrivateKind::Container;
        // Splitting and integer conversion produce private string views.
        // The shared planner checks the receiver, delegate and all uses.
        if(i.op == _OP_PREPCALLK && i._arg2 && i._arg1 >= 0 && i._arg1 < p->_nliterals) {
            const auto &key = p->_literals[i._arg1];
            if(sq_type(key) == OT_STRING) {
                const auto *name = _string(key);
                if((name->_len == 5 && !memcmp(name->_val, _SC("split"), 5 * sizeof(SQChar))) ||
                   (name->_len == 8 && !memcmp(name->_val, _SC("tostring"), 8 * sizeof(SQChar))))
                    return A64PrivateKind::Container;
            }
        }
        if(sq_type(stack[0]) != OT_TABLE) continue;
        if(i.op == _OP_CLOSURE) kind = A64PrivateKind::Scalar;
        if(i.op == _OP_PREPCALLK && !i._arg2 && i._arg1 >= 0 && i._arg1 < p->_nliterals) {
            const auto &key = p->_literals[i._arg1];
            SQObjectPtr target;
            if(sq_type(key) != OT_STRING || !_table(stack[0])->GetRaw(key, target)) continue;
            if(sq_type(target) == OT_CLASS ||
               (sq_type(target) == OT_NATIVECLOSURE &&
                (sq_nativeclosure_is_base_array(_nativeclosure(target)) ||
                 (!_nativeclosure(target)->_env && _nativeclosure(target)->_function == sq_std_string_split_fn()))))
                return A64PrivateKind::Container;
            if(sq_type(target) == OT_CLOSURE) kind = A64PrivateKind::Scalar;
            if(sq_type(target) == OT_NATIVECLOSURE) {
                const auto *spec = sq_native_math_spec(_nativeclosure(target)->_function);
                if(spec && arena_unary_instruction(spec->kind)) math = true;
            }
        }
    }
    if(captured_use && loops && kind == A64PrivateKind::None) return A64PrivateKind::Container;
    if(walks && SQJitArenaInput::hasArrayArgument(p, stack)) return A64PrivateKind::Container;
    // The integer emitter lacks value comparisons and the precise emitter
    // lacks short-circuit edges. A closed scalar body can handle both, and
    // can use the same loop warmup policy as other private computations.
    // A single compiled frame can retain accumulators across nested loops
    // and avoid republishing temporaries around pure numeric calls.
    if(sq_type(stack[0]) == OT_TABLE && kind == A64PrivateKind::None) {
        if(loops && math) return A64PrivateKind::Math;
        if(((comparison && shortCircuit) || loops > 1) && sqjit_a64_scalar_body(p))
            return A64PrivateKind::Local;
    }
    return kind;
}

bool sqjit_a64_arena_candidate(SQFunctionProto *p, SQObjectPtr *stack)
{
    return sqjit_a64_private_kind(p, stack) != A64PrivateKind::None;
}

static bool sqjit_a64_try_arena(SQFunctionProto *p, SQObjectPtr *stack, SQClosure *cl,
                                SQJitNative *native, SQJitCompileAttempt &analysis)
{
    if(!cl || !cl->_function || !p || !stack || !native ||
       sizeof(SQFloat) != 8 || sizeof(SQInteger) != 8) return false;
    if(native->_scalarized) {
        // A guarded object plan has already resolved classes, operators and
        // default arguments. Its private registers need no VM stack slots.
        if(p == cl->_function || p->_nparameters != cl->_function->_nparameters ||
           p->_ninstructions > 512 || !sqjit_a64_scalar_body(p, true)) return false;
        A64ArenaCompiler compiler;
        return compiler.build(p, stack, cl, native, analysis, cl->_function);
    }
    const auto kind = sqjit_a64_private_kind(p, stack);
    if(kind == A64PrivateKind::None || !cl->_root || sq_type(cl->_root->_obj) != OT_TABLE) return false;
    A64ArenaCompiler compiler;
    if(sq_type(stack[0]) != OT_TABLE || _table(stack[0]) != _table(cl->_root->_obj)) {
        // Calling a closure through a collection supplies the collection
        // as this. Only substitute its lexical root for analysis if no
        // instruction can observe or overwrite the receiver.
        if(kind != A64PrivateKind::Container || p->_nfunctions ||
           !SQJitArenaInput::canSubstituteRoot(p)) return false;
        SQObjectPtr args[8];
        args[0] = cl->_root->_obj;
        for(int k = 1; k < p->_nparameters; ++k) args[k] = stack[k];
        return compiler.build(p, args, cl, native, analysis);
    }
    if(kind == A64PrivateKind::Container && p->_nfunctions && !p->_noutervalues &&
       !p->_bgenerator && !p->_varparams && !p->_ndefaultparams &&
       p->_nparameters >= 1 && p->_nparameters <= p->_stacksize) {
        SQObjectPtr lowered;
        std::vector<SQInteger> writes;
        if(lower_array_reduce(p, stack, lowered, compiler.arrayStages, writes)) {
            compiler.reductionStart = writes.front();
            return compiler.build(_funcproto(lowered), stack, cl, native, analysis, p);
        }
        if(sqjit_lower_local_closures(p, stack, cl, compiler.func_bindings, writes, lowered, true,
                                      A64ArenaCompiler::hasLocalClone(p)))
            return compiler.build(_funcproto(lowered), stack, cl, native, analysis, p);
        // Keep private byte predicates intact for shared arena analysis.
        return A64ArenaCompiler().build(p, stack, cl, native, analysis);
    }
    if(kind == A64PrivateKind::Container || kind == A64PrivateKind::Local)
        return compiler.build(p, stack, cl, native, analysis);
    if(kind == A64PrivateKind::Math)
        return compiler.build(p, stack, cl, native, analysis, nullptr, true);

    // Inline known root helpers before replacing local factories and their
    // calls. Captured values must stay private to this single invocation.
    if(p->_nparameters < 1 || p->_nparameters > 8 || p->_nparameters > p->_stacksize) return false;
    for(int k = 1; k < p->_nparameters; ++k)
        if(sq_type(stack[k]) != OT_INTEGER) return false;
    auto *original = p;
    SQJitScalarInlinePlan helpers;
    std::vector<SQInteger> writes;
    if(helpers.Build(p, stack, cl, true)) {
        if(helpers.param_closure.param >= 0) return false;
        if(helpers.has_self_calls)
            return compiler.build(p, stack, cl, native, analysis, nullptr, true);
        compiler.num_bindings = std::move(helpers.numeric_bindings);
        compiler.func_bindings = std::move(helpers.bindings);
        writes = std::move(helpers.temporary_writes);
        p = helpers.Lowered();
    }
    SQObjectPtr cells;
    if(sqjit_lower_local_closures(p, stack, cl, compiler.func_bindings, writes, cells))
        p = _funcproto(cells);
    if(p == original) return compiler.build(p, stack, cl, native, analysis, nullptr, true);
    return compiler.build(p, stack, cl, native, analysis, original);
}
