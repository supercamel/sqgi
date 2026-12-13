// Only scalars cross this native entry. Arrays are local to the invocation.
// No operation in a compiled body can call the VM or mutate a user object,
// so on failure it is safe to discard all scratch and replay from the start.
#include "sqjit_scalar_inline.h"
#include "sqjit_object_inline.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>

extern bool sq_nativeclosure_is_base_array(SQNativeClosure *);
extern bool sq_nativeclosure_is_default_len(SQNativeClosure *);
extern bool sq_nativeclosure_is_array_append(SQNativeClosure *);
extern bool sq_nativeclosure_is_array_pop(SQNativeClosure *);
extern bool sq_nativeclosure_is_array_sort(SQNativeClosure *);
extern SQFUNCTION sq_std_string_split_fn();

namespace {
#include "sqjit_arena_runtime.inc"
#include "sqjit_arena_plan.inc"

struct A64ArenaStorage {
    SQJitObjArena arena;
    SQJitArenaArr *reuse[32];

    // Array references are stable descriptor addresses. Only their data
    // buffers may move. Fall back before the descriptor pool would relocate.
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
        if(s->arena.arr_len >= s->arena.arr_cap) return nullptr;
        SQInteger id = arena_filled_array(&s->arena, count, fill);
        if(!id) return nullptr;
        auto *a = &s->arena.arrs[id];
        if(site >= 0) s->reuse[site] = a;
        return a;
    }

    static SQJitArenaArr *grow(A64ArenaStorage *s, SQJitArenaArr *a, SQInteger value)
    {
        return arena_arr_append(&s->arena, a - s->arena.arrs, value) ? a : nullptr;
    }
};

struct A64ArenaArtifact {
    SQJitCode entry, body;
    SQObjectType parameters[8], result;
    SQObjectPtr arrayConstructor;
    SQInteger delegates;
    bool writesTemp, floating;
    using Body = SQInteger (*)(A64ArenaStorage *, SQInteger *);

    static SQInteger run(SQObjectPtr *stack, SQObjectPtr *out, SQClosure *cl, A64ArenaArtifact *a)
    {
        if(!cl || cl->_env || !cl->_root || sq_type(cl->_root->_obj) != OT_TABLE ||
           sq_type(stack[0]) != OT_TABLE || _table(cl->_root->_obj) != _table(stack[0]))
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
        SQInteger slots[128];
        for(SQInteger n = 1; n < p->_nparameters; ++n) {
            if(sq_type(stack[n]) != a->parameters[n]) return SQ_JIT_NATIVE_GUARD_FAILED;
            std::memcpy(&slots[n], &stack[n]._unVal, sizeof(SQInteger));
        }
        A64ArenaStorage storage;
        arena_init(&storage.arena, 1);
        std::fill_n(storage.reuse, 32, nullptr);
        bool success = reinterpret_cast<Body>(a->body.Entry())(&storage, slots) != 0;
        arena_destroy(&storage.arena);
        if(!success) return SQ_JIT_NATIVE_GUARD_FAILED;
        if(vm && a->writesTemp) vm->temp_reg.Null();
        if(a->result == OT_FLOAT) {
            SQFloat f;
            std::memcpy(&f, slots, sizeof(f));
            *out = f;
        } else if(a->result == OT_BOOL) *out = (slots[0] != 0);
        else *out = slots[0];
        if(sqjit_diag_trace_enabled(p))
            scprintf(_SC("[sqjit] executed native array arena '%s'\n"), sqjit_diag_proto_name(p));
        return SQ_JIT_NATIVE_RETURNED;
    }
};

struct A64ArenaOptions { static constexpr bool extended = true; };

struct A64ArrayCompiler : SQJitArenaPlan<A64ArenaOptions> {
    SQJitA64Buffer code = {};
    bool ok = true;
    std::vector<SQJitA64Reloc> branches;
    std::vector<int> regs, fpRegs;
    std::vector<SQInteger> labels;
    bool nested = false;
    int cachedArray = -1;

    // X19 and X20 address storage and spill slots. Each bytecode slot has
    // one location on every edge. Mixed-use slots carry raw bits.
    // Leave X0-X3 for helper arguments and X9-X11, X16-X17 for scratch.
    void allocate(const ArenaUnit &u) {
        std::vector<int> visits(u.proto->_stacksize), order;
        std::vector<bool> fp(visits.size()), general(visits.size());
        for(int k = 0; k < u.proto->_stacksize; ++k) order.push_back(k);
        for(int ip = 0; ip < u.proto->_ninstructions; ++ip) {
            if(u.state[ip].empty()) continue;
            const auto &f = u.analysis.facts[ip];
            for(int k : order) {
                if(f.reads.test(k) || f.writes.test(k)) ++visits[k];
                if(f.reads.test(k)) {
                    if(u.state[ip][k].kind == AK_FLOAT) fp[k] = true;
                    else general[k] = true;
                }
            }
        }
        std::stable_sort(order.begin(), order.end(), [&](int x, int y) { return visits[x] > visits[y]; });
        regs.assign(order.size(), -1);
        fpRegs.assign(order.size(), -1);
        const int pool[] = {21,22,23,24,25,26,27,28,4,5,6,7,8,12,13,14,15};
        size_t next = 0;
        int nextFP = 2;
        for(int k : order) {
            if(!visits[k]) break;
            if(nextFP == 8) nextFP = 16; // D8-D15 are callee saved.
            if(fp[k] && !general[k] && nextFP < 32) fpRegs[k] = nextFP++;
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
        else ldr(tmp, 20, k*8);
        return tmp;
    }
    int output(int k, int tmp = 9) const { return regs[k] < 0 ? tmp : regs[k]; }
    void put(int k, int r) {
        if(fpRegs[k] >= 0) word(0x9e670000u | (r << 5) | fpRegs[k]);
        else if(regs[k] < 0) str(r, 20, k*8);
        else mov(regs[k], r);
    }
    void constant(int k, SQInteger v) { int r = output(k); imm(r, v); put(k, r); }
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
    void guard(int cond) { branch(-1, cond); }
    void call(const void *fn, const ArenaUnit &u, int ip) {
        cachedArray = -1;
        // A grow call is on the cold edge of append. Preserve the input
        // slots there as well, since the result can alias the receiver.
        auto save = [&](bool store) {
            for(size_t k = 0; k < regs.size(); ++k) {
                int r = regs[k];
                if(!u.analysis.live_in[ip].test(k)) continue;
                if(fpRegs[k] >= 0) {
                    if(store) ok &= sqjit_a64_emit_str_float(&code, fpRegs[k], 20, k*8);
                    else ok &= sqjit_a64_emit_ldr_float(&code, fpRegs[k], 20, k*8);
                } else if(r >= 0 && r < 19) {
                    if(store) str(r, 20, k*8);
                    else ldr(r, 20, k*8);
                }
            }
        };
        save(true);
        mov(0, 19);
        imm(16, (SQInteger)(intptr_t)fn);
        ok &= sqjit_a64_emit_blr_x16(&code);
        zero(0);
        guard(SQ_JIT_A64_EQ);
        save(false);
    }
    // Reuse a descriptor only if its previous value is dead at this
    // allocation and no container could still hold an alias.
    void create(const ArenaUnit &u, int ip, int dst, int args) {
        int site = u.arr_site_at[ip];
        if(site < 0 || site >= 32) { ok = false; return; }
        bool reuse = !nested;
        for(int k = 0; reuse && k < u.proto->_stacksize; ++k) {
            const auto &v = u.state[ip][k];
            if(u.analysis.live_in[ip].test(k) && v.kind == AK_ARR && (v.mask & (1u << site))) reuse = false;
        }
        if(args < 0) { imm(1, 0); imm(2, 0); }
        else { mov(1, get(args+1, 1)); mov(2, get(args+2, 2)); }
        imm(3, reuse ? site : -1);
        call((const void *)A64ArenaStorage::create, u, ip);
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
        } else if(kind == AK_INT || kind == AK_BOOL || kind == AK_NULL || kind == AK_ARR) zero(r);
        else ok = false;
    }
    static SQInteger bits(const SQObjectPtr &v) {
        if(sq_type(v) == OT_NULL) return 0;
        SQInteger raw;
        std::memcpy(&raw, &v._unVal, sizeof(raw));
        return raw;
    }
    bool emit(const ArenaUnit &u, int ip);
    bool build(SQFunctionProto *p, SQObjectPtr *stack, SQClosure *cl, SQJitNative *native);
};

bool A64ArrayCompiler::emit(const ArenaUnit &u, int ip)
{
    const auto &i = u.proto->_instructions[ip];
    const auto &st = u.state[ip];
    const int d = i._arg0, a = i._arg1, b = i._arg2, c = i._arg3;
    const SQOpcode op = (SQOpcode)i.op;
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
    case _OP_LOADINT: constant(d, sqjit_loadint_value(i)); break;
    case _OP_LOADBOOL: constant(d, a); break;
    case _OP_LOADNULLS:
        for(int n = 0; n < a; ++n) put(d+n, 31);
        break;
    case _OP_DLOAD: case _OP_LOAD:
        constant(d, bits(u.proto->_literals[a]));
        if(op == _OP_DLOAD) constant(b, bits(u.proto->_literals[c]));
        break;
    case _OP_MOVE: case _OP_DMOVE:
        put(d, get(a, 9));
        if(op == _OP_DMOVE) put(b, get(c, 9));
        break;
    case _OP_INCL: case _OP_PINCL: {
        int src = get(a, 9);
        if(op == _OP_PINCL && d != 255) put(d, src);
        step(src, src);
        put(a, src);
        break;
    }
    case _OP_NEG: case _OP_BWNOT: {
        int src = get(a, 9);
        if(st[a].kind == AK_FLOAT) {
            toFP(0, src, AK_FLOAT);
            ok &= sqjit_a64_emit_fneg_float(&code, 0, 0);
            fromFP(9);
        } else word((op == _OP_NEG ? 0xcb0003e9u : 0xaa2003e9u) | (src << 16));
        put(d, 9);
        break;
    }
    case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD: case _OP_BITW: {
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
        int left = get(b, 9), right = 10;
        AKind lk = st[b].kind, rk;
        if(eq && c) {
            const auto &v = u.proto->_literals[a];
            rk = sq_type(v) == OT_INTEGER ? AK_INT : sq_type(v) == OT_FLOAT ? AK_FLOAT :
                 sq_type(v) == OT_BOOL ? AK_BOOL : sq_type(v) == OT_NULL ? AK_NULL : AK_CONFLICT;
            imm(10, bits(v));
        } else { right = get(rhs, 10); rk = st[rhs].kind; }
        unsigned cc = op == _OP_NE ? SQ_JIT_A64_EQ : SQ_JIT_A64_NE;
        if(lk == AK_FLOAT || rk == AK_FLOAT) {
            toFP(0, left, lk);
            toFP(1, right, rk);
            if(eq) ok &= sqjit_a64_emit_fcmp_float(&code, 0, 1);
            else if(lk == rk) ok &= sqjit_a64_emit_float_compare(&code, (CmpOP)c, &cc);
            else {
                ok &= sqjit_a64_emit_fcmp_float(&code, 0, 1);
                if(c != CMP_L && c != CMP_LE && c != CMP_G && c != CMP_GE) return false;
                cc = c == CMP_L ? SQ_JIT_A64_PL : c == CMP_GE ? SQ_JIT_A64_MI :
                     c == CMP_LE ? SQ_JIT_A64_HI : SQ_JIT_A64_LS;
            }
        } else {
            if(eq) {
                if(!((lk == rk && (lk == AK_INT || lk == AK_BOOL)) ||
                    ((lk == AK_NULL || lk == AK_ARR) && (rk == AK_NULL || rk == AK_ARR)))) return false;
            } else if(lk != AK_INT || rk != AK_INT || !sqjit_a64_cmp_false_cond((CmpOP)c, &cc)) return false;
            cmp(left, right);
        }
        if(op == _OP_JCMP) branch(ip+1+a, cc);
        else {
            ok &= sqjit_a64_emit_cset(&code, 9, cc ^ 1);
            put(d, 9);
        }
        break;
    }
    case _OP_NEWOBJ:
        if(c != NOT_ARRAY) return false;
        create(u, ip, d, -1);
        break;
    case _OP_APPENDARRAY:
        mov(1, array(u, ip, d));
        if(b == AAT_STACK) mov(2, get(a, 2));
        else if(b == AAT_LITERAL) imm(2, bits(u.proto->_literals[a]));
        else imm(2, (SQInt32)a);
        append(u, ip, 255);
        break;
    case _OP_PREPCALLK: case _OP_PREPCALL:
        if(st[b].kind == AK_ARR) put(c, array(u, ip, b));
        else if(st[b].kind == AK_ROOT) put(c, 31);
        else return false;
        // Call target and receiver have already been resolved by the plan.
        put(d, 31);
        break;
    case _OP_CALL:
        if(st[a].kind == AK_PREP_ARRAY_CTOR) create(u, ip, d, b);
        else if(st[a].kind == AK_PREP_ARR) {
            int ptr = array(u, ip, b);
            if(st[a].ref_id == 0) {
                mov(1, ptr);
                mov(2, get(b+1, 2));
                append(u, ip, d);
            } else if(st[a].ref_id == 1) {
                if(d != 255) { ldr(10, ptr, offsetof(SQJitArenaArr,len)); put(d, 10); }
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
    case _OP_GET: case _OP_GETK: case _OP_SET: {
        if(op == _OP_GET && st[a].kind == AK_STR_LIT && st[a].str_lit) {
            // Literal strings belong to the compiled prototype. Negative
            // indices and out-of-range accesses replay in the interpreter.
            if(sizeof(SQChar) != 1) return false;
            int index = get(b, 10);
            imm(11, st[a].str_lit->_len);
            cmp(index, 11);
            guard(SQ_JIT_A64_HS);
            imm(11, (SQInteger)(intptr_t)st[a].str_lit->_val);
            word(0x38606969u | (index << 16)); // ldrb w9, [x11, index]
            put(d, 9);
            break;
        }
        int index = op == _OP_GETK ? checkedIndex(u, ip, b, a, true) : checkedIndex(u, ip, a, b);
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
        int index = checkedIndex(u, ip, inc ? a : (uint32_t)a >> 16, b);
        ok &= sqjit_a64_emit_add_reg_lsl(&code, 11, 16, index, 3);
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
        if(d == 255 || st[a].kind != root_ret) return false;
        str(get(a, 9), 20, 0);
        branch(-2);
        break;
    default: return false;
    }
    return ok;
}

bool A64ArrayCompiler::build(SQFunctionProto *p, SQObjectPtr *stack, SQClosure *cl, SQJitNative *native)
{
    SQJitCompileAttempt analysis(p, SQ_JIT_BACKEND_AARCH64);
    if(!Analyze(p, stack, cl, native, analysis) || units.size() != 1 || !classes.empty() ||
       arr_elem_types.empty() || !tbl_val_types.empty() || !num_bindings.empty() ||
       !func_bindings.empty() || text_methods || text_storage || string_length ||
       mixed_values || optional_fields || (arr_del_flags & 4)) return false;
    for(const auto &v : arr_elem_types) {
        if(v.kind == AK_ARR) nested = true;
        else if(v.kind != AK_INT && v.kind != AK_FLOAT && v.kind != AK_BOOL &&
                v.kind != AK_NULL && v.kind != AK_UNSET) return false;
    }
    for(auto &a : root_args) if(a.kind == AK_VIEW) return false;
    const auto &u = units.front();
    allocate(u);
    labels.assign(p->_ninstructions, -1);
    if(!sqjit_a64_emit_prologue(&code, 48)) return false;
    for(int r = 23; r <= 28; ++r) str(r, 31, (r-23)*8);
    for(int k = 1; k < p->_nparameters; ++k) {
        if(regs[k] >= 0) ldr(regs[k], 20, k*8);
        if(fpRegs[k] >= 0) ok &= sqjit_a64_emit_ldr_float(&code, fpRegs[k], 20, k*8);
    }
    for(int ip = 0; ip < p->_ninstructions; ++ip) {
        if(u.state[ip].empty()) continue;
        labels[ip] = code.size;
        if(u.analysis.leaders[ip]) cachedArray = -1;
        if(!emit(u, ip)) return false;
        if(cachedArray >= 0 && (u.analysis.facts[ip].writes.test(cachedArray) ||
                               p->_instructions[ip].op == _OP_CALL)) cachedArray = -1;
    }
    SQInteger fail = code.size;
    for(int r = 23; r <= 28; ++r) ldr(r, 31, (r-23)*8);
    ok &= sqjit_a64_emit_epilogue(&code, 48, 0);
    SQInteger done = code.size;
    for(int r = 23; r <= 28; ++r) ldr(r, 31, (r-23)*8);
    ok &= sqjit_a64_emit_epilogue(&code, 48, 1);
    if(!ok) return false;
    for(auto &b : branches) {
        if(b.target_ip < -2 || b.target_ip >= p->_ninstructions) return false;
        auto dest = b.target_ip == -2 ? done : b.target_ip == -1 ? fail : labels[b.target_ip];
        if(dest < 0 || !sqjit_a64_patch_branch(&code, b.patch_offset, dest, b.conditional, b.cond))
            return false;
    }

    std::unique_ptr<A64ArenaArtifact> a(new A64ArenaArtifact);
    if(!a->body.Install(code.bytes, code.size)) return false;
    a->delegates = arr_del_flags;
    if(!analyzeTemporary(a->writesTemp)) return false;
    a->floating = uses_float;
    a->arrayConstructor = array_constructor;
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
} // namespace

bool sqjit_a64_arena_candidate(SQFunctionProto *p, SQObjectPtr *stack)
{
    if(!p || !stack || sizeof(SQFloat) != 8 || sizeof(SQInteger) != 8 ||
       p->_stacksize > 128 || p->_ninstructions > 512 || sq_type(stack[0]) != OT_TABLE) return false;
    // The arena can only help a function that creates its own arrays.
    for(int ip = 0; ip < p->_ninstructions; ++ip) {
        auto &i = p->_instructions[ip];
        if(i.op == _OP_NEWOBJ && i._arg3 == NOT_ARRAY) return true;
        if(i.op == _OP_PREPCALLK && !i._arg2 && i._arg1 >= 0 && i._arg1 < p->_nliterals) {
            const auto &key = p->_literals[i._arg1];
            SQObjectPtr target;
            if(sq_type(key) == OT_STRING && _table(stack[0])->GetRaw(key, target) &&
               sq_type(target) == OT_NATIVECLOSURE && sq_nativeclosure_is_base_array(_nativeclosure(target)))
                return true;
        }
    }
    return false;
}

static bool sqjit_a64_try_arena(SQFunctionProto *p, SQObjectPtr *stack, SQClosure *cl, SQJitNative *native)
{
    return cl && sqjit_a64_arena_candidate(p, stack) && A64ArrayCompiler().build(p, stack, cl, native);
}
