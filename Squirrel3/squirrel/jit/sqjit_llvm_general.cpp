/* Unified general-purpose speculative LLVM bytecode JIT tier.
 *
 * Compiles arbitrary Squirrel functions (including escaping heap objects,
 * persistent mutable classes/arrays/tables/closures, allocations, calls,
 * and recursion) with:
 *  - Flow-sensitive per-IP scalar unboxing (int / float / bool in LLVM SSA)
 *  - Inline fast-path numeric ALU & refcount operations
 *  - Feedback-guided 1..6-way polymorphic escaping SQInstance::_values[idx] access
 *    with dead constant-key _OP_LOAD elision
 *  - Direct escaping SQArray indexing & SQOuter::_valptr access
 *  - Cross-function speculative inlining (methods & proto-monomorphic closures)
 *    with cold multi-frame deoptimization reconstruction
 *  - Inline fast JIT-to-JIT direct calls (bypassing SQVM::Execute and LeaveFrame)
 *  - Precise cold deoptimization (SQ_JIT_NATIVE_SIDE_EXIT) & epoch invalidation
 */
#include "sqpcheader.h"
#include "sqvm.h"
#include "sqbytecode.h"
#include "sqtable.h"
#include "sqclass.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqarray.h"
#include "sqstring.h"
#include "sqjit.h"
#include "sqjit_backend.h"
#include "sqjit_context.h"
#include "sqjit_diagnostics.h"
#include "sqjit_feedback.h"
#include "sqjit_intrinsics.h"
#include "sqjit_llvm_general.h"
#include "sqjit_llvm_compare.h"
#include "sqjit_llvm_float.h"
#include "sqjit_ir.h"
#include "llvm_jit.h"

#include <cmath>

#include <llvm-c/Analysis.h>
#include <llvm-c/Core.h>
#include <llvm-c/Error.h>
#include <llvm-c/Target.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

extern bool sq_nativeclosure_is_array_append(SQNativeClosure *);
extern bool sq_nativeclosure_is_default_tostring(SQNativeClosure *);
extern int sq_stdmath_extra_kind(SQFUNCTION);

static double gen_math_sqrt(double x) { return std::sqrt(x); }
static double gen_math_sin(double x) { return std::sin(x); }
static double gen_math_cos(double x) { return std::cos(x); }
static double gen_math_tan(double x) { return std::tan(x); }
static double gen_math_asin(double x) { return std::asin(x); }
static double gen_math_acos(double x) { return std::acos(x); }
static double gen_math_atan(double x) { return std::atan(x); }
static double gen_math_exp(double x) { return std::exp(x); }
static double gen_math_log(double x) { return std::log(x); }
static double gen_math_log10(double x) { return std::log10(x); }
static double gen_math_floor(double x) { return std::floor(x); }
static double gen_math_ceil(double x) { return std::ceil(x); }
static double gen_math_fabs(double x) { return std::fabs(x); }
static double gen_math_tanh(double x) { return std::tanh(x); }
static double gen_math_atan2(double y, double x) { return std::atan2(y, x); }
static double gen_math_pow(double x, double y) { return std::pow(x, y); }
static double gen_math_hypot(double x, double y) { return std::hypot(x, y); }

// A script can suspend through a call to a native function or another
// script. Ordinary leaves (including field-only constructors) can use
// out-of-line native calls on any VM. Metamethods cannot suspend.
bool sqjit_llvm_may_suspend(const SQFunctionProto *p) {
    if(!p || p->_bgenerator) return true;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        switch(p->_instructions[ip].op) {
            case _OP_CALL: case _OP_TAILCALL: case _OP_RESUME: case _OP_YIELD: return true;
            default: break;
        }
    }
    return false;
}

namespace {

static SQInteger gen_needs_vm_call(const SQObjectPtr *fn) {
    SQObjectPtr ctor;
    if(sq_type(*fn) == OT_CLASS) {
        if(!_class(*fn)->GetConstructor(ctor)) return 0;
        fn = &ctor;
    }
    return sq_type(*fn) == OT_CLOSURE && sqjit_llvm_may_suspend(_closure(*fn)->_function);
}

static void checked(LLVMErrorRef e) {
    if(e) {
        char *msg = LLVMGetErrorMessage(e);
        std::string s = msg ? msg : "LLVM general JIT error";
        if(msg) LLVMDisposeMessage(msg);
        throw std::runtime_error(s);
    }
}

struct GenArtifact {
    std::shared_ptr<sqgi_llvm::SharedJit> shared_jit;
    LLVMOrcResourceTrackerRef rt = nullptr;
    std::vector<SQObjectPtr> weak_classes;
    std::vector<SQClass *> raw_classes;
    std::vector<SQObjectPtr> weak_protos;
    std::vector<SQFunctionProto *> raw_protos;
    std::vector<SQObjectPtr> weak_natives;
    std::vector<SQNativeClosure *> raw_natives;
    ~GenArtifact() {
        if(shared_jit && rt) shared_jit->remove_rt(rt);
    }
    static void release(void *p) { delete static_cast<GenArtifact *>(p); }
};

// ---------------- Runtime Helpers (called on slow/cold paths) ----------------

static SQInteger gen_fp_env_safe() {
#if defined(__x86_64__) || defined(_M_X64)
    return (_mm_getcsr() & 0x7F80u) == 0x1F80u ? 1 : 0;
#elif defined(__aarch64__)
    uint64_t fpcr = 0;
    __asm__ volatile("mrs %0, fpcr" : "=r"(fpcr));
    return (fpcr & ((3ULL << 22) | (1ULL << 24) | (0x1FULL << 8))) == 0 ? 1 : 0;
#else
    return 1;
#endif
}

static SQInteger gen_guards_alive(const GenArtifact *art) {
    for(size_t i = 0; i < art->weak_classes.size(); ++i) {
        const SQObjectPtr &w = art->weak_classes[i];
        if(sq_type(w) != OT_WEAKREF) return 0;
        const SQObject &o = _weakref(w)->_obj;
        if(sq_type(o) != OT_CLASS || _class(o) != art->raw_classes[i]) return 0;
    }
    for(size_t i = 0; i < art->weak_protos.size(); ++i) {
        const SQObjectPtr &w = art->weak_protos[i];
        if(sq_type(w) != OT_WEAKREF) return 0;
        const SQObject &o = _weakref(w)->_obj;
        if(sq_type(o) != OT_FUNCPROTO || _funcproto(o) != art->raw_protos[i]) return 0;
    }
    for(size_t i = 0; i < art->weak_natives.size(); ++i) {
        const SQObjectPtr &w = art->weak_natives[i];
        if(sq_type(w) != OT_WEAKREF) return 0;
        const SQObject &o = _weakref(w)->_obj;
        if(sq_type(o) != OT_NATIVECLOSURE || _nativeclosure(o) != art->raw_natives[i]) return 0;
    }
    return 1;
}

static void gen_release_ref(SQRefCounted *rc) {
    rc->Release();
}

static void gen_assign_scalar(SQObjectPtr *dst, SQInteger ot, SQInteger bits) {
    SQObject val;
    val._type = (SQObjectType)ot;
    std::memcpy(&val._unVal, &bits, sizeof(bits));
    *dst = val;
}

static void gen_copy_slot(SQObjectPtr *dst, const SQObjectPtr *src) {
    *dst = *src;
}

static void gen_deref_copy(SQObjectPtr *dst, const SQObjectPtr *src) {
    *dst = _realval(*src);
}

static void gen_load_nulls(SQObjectPtr *frame, SQInteger first, SQInteger count) {
    for(SQInteger i = 0; i < count; ++i) frame[first + i].Null();
}

static void gen_load_root(SQVM *vm, SQObjectPtr *dst) {
    SQWeakRef *w = _closure(vm->ci->_closure)->_root;
    if(sq_type(w->_obj) != OT_NULL) *dst = w->_obj;
    else *dst = vm->_roottable;
}

static void gen_get_base(SQClosure *clo, SQObjectPtr *dst) {
    *dst = clo->_base;
}

static void gen_close_outers(SQVM *vm, SQInteger stackbase, SQInteger slot) {
    if(vm->_openouters) vm->CloseOuters(&vm->_stack._vals[stackbase + slot]);
}

static SQInteger gen_set_outer(SQClosure *clo, SQObjectPtr *frame, SQInteger dst, SQInteger oidx, SQInteger val_reg) {
    SQOuter *outer = _outer(clo->_outervalues[oidx]);
    *outer->_valptr = frame[val_reg];
    if(dst != 255) frame[dst] = frame[val_reg];
    return 1;
}

static inline void sync_ci_ip(SQVM *vm, SQClosure *cur_clo, SQInteger ip) {
    if(vm->ci && sq_type(vm->ci->_closure) == OT_CLOSURE && _closure(vm->ci->_closure) == cur_clo) {
        vm->ci->_ip = &cur_clo->_function->_instructions[ip + 1];
    }
}

static SQInteger gen_closure_op(SQVM *vm, SQClosure *cur_clo, SQInteger stackbase, SQInteger ip,
                                SQInteger dst, SQInteger fidx, SQInteger bound_target) {
    sync_ci_ip(vm, cur_clo, ip);
    SQFunctionProto *sub = _funcproto(cur_clo->_function->_functions[fidx]);
    SQObjectPtr target;
    if(!vm->CLOSURE_OP(target, sub, bound_target)) return 0;
    vm->_stack._vals[stackbase + dst] = target;
    return 1;
}

static SQInteger gen_newobj(SQVM *vm, SQClosure *cur_clo, SQInteger stackbase, SQInteger ip,
                            SQInteger dst, SQInteger size_arg, SQInteger kind) {
    sync_ci_ip(vm, cur_clo, ip);
    SQObjectPtr *stack = &vm->_stack._vals[stackbase];
    if(kind == NOT_ARRAY) {
        SQArray *arr = SQArray::Create(_ss(vm), 0);
        arr->Reserve(size_arg);
        stack[dst] = arr;
        return 1;
    }
    if(kind == NOT_TABLE) {
        stack[dst] = SQTable::Create(_ss(vm), size_arg);
        return 1;
    }
    const auto &ins = cur_clo->_function->_instructions[ip];
    if(!vm->CLASS_OP(stack[dst], ins._arg1, ins._arg2)) return 0;
    return 1;
}

static SQInteger gen_appendarray(SQVM *vm, SQClosure *cur_clo, SQInteger stackbase, SQInteger ip,
                                 SQInteger arr_reg, SQInteger val_arg, SQInteger aat) {
    (void)ip;
    SQObjectPtr *stack = &vm->_stack._vals[stackbase];
    SQArray *arr = _array(stack[arr_reg]);
    switch((AppendArrayType)aat) {
    case AAT_STACK:   arr->Append(stack[val_arg]); break;
    case AAT_LITERAL: arr->Append(cur_clo->_function->_literals[val_arg]); break;
    case AAT_INT:     arr->Append(SQObjectPtr((SQInteger)(SQInt32)val_arg)); break;
    case AAT_FLOAT: {
        SQFloat f;
        std::memcpy(&f, &val_arg, sizeof(f));
        arr->Append(SQObjectPtr(f));
        break;
    }
    case AAT_BOOL:    arr->Append(SQObjectPtr(val_arg != 0)); break;
    default: return 0;
    }
    return 1;
}

static SQInteger gen_arr_append_fast(SQObjectPtr *arr_slot, SQObjectPtr *val_slot, SQObjectPtr *dst_slot) {
    if(sq_type(*arr_slot) != OT_ARRAY) return 0;
    _array(*arr_slot)->Append(*val_slot);
    if(dst_slot) *dst_slot = *arr_slot;
    return 1;
}

static SQInteger gen_int_tostring(SQVM *vm, SQObjectPtr *dst, SQInteger val) {
    SQSharedState *ss = _ss(vm);
    if((SQUnsignedInteger)val < 100) {
        *dst = ss->GetSmallIntString(val);
        return 1;
    }
    char buf[32];
    char *end = buf + sizeof(buf);
    char *p = end;
    uint64_t u = val < 0 ? (uint64_t)(-(val + 1)) + 1 : (uint64_t)val;
    do { *--p = (char)('0' + (u % 10)); u /= 10; } while(u != 0);
    if(val < 0) *--p = '-';
    SQInteger len = (SQInteger)(end - p);
    SQString *s = SQString::CreateUninterned(ss, len, len);
    std::memcpy(s->_val, p, (size_t)len);
    *dst = s;
    return 1;
}

static SQInteger gen_str_concat(SQVM *vm, SQObjectPtr *dst, const SQObjectPtr *lhs, const SQObjectPtr *rhs) {
    if(sq_type(*lhs) == OT_STRING && sq_type(*rhs) == OT_STRING) {
        SQString *a = _string(*lhs), *b = _string(*rhs);
        SQInteger al = a->_len, bl = b->_len;
        if(al == 0) { *dst = *rhs; return 1; }
        if(bl == 0) { *dst = *lhs; return 1; }
        SQInteger nlen = al + bl;
        SQString *res = SQString::CreateUninterned(_ss(vm), nlen, nlen);
        std::memcpy(res->_val, a->_val, sq_rsl(al));
        std::memcpy(res->_val + al, b->_val, sq_rsl(bl));
        *dst = res;
        return 1;
    }
    SQObjectPtr res;
    if(!vm->StringCat(*lhs, *rhs, res)) return 0;
    *dst = res;
    return 1;
}

static SQInteger gen_get_general(SQVM *vm, SQClosure *cur_clo, SQInteger stackbase, SQInteger ip,
                                 SQInteger dst, SQInteger recv_reg, SQInteger key_arg, SQInteger is_k) {
    sync_ci_ip(vm, cur_clo, ip);
    SQObjectPtr *stack = &vm->_stack._vals[stackbase];
    const SQObjectPtr &recv = stack[recv_reg];
    const SQObjectPtr &key = is_k ? cur_clo->_function->_literals[key_arg] : stack[key_arg];
    if(sq_type(recv) == OT_TABLE) {
        SQObjectPtr *slot = _table(recv)->GetRawSlot(key);
        if(slot) {
            stack[dst] = _realval(*slot);
            return 1;
        }
    }
    SQObjectPtr res;
    if(!vm->Get(recv, key, res, 0, recv_reg)) return 0;
    stack = &vm->_stack._vals[stackbase];
    stack[dst] = res;
    return 1;
}

static SQInteger gen_set_general(SQVM *vm, SQClosure *cur_clo, SQInteger stackbase, SQInteger ip,
                                 SQInteger dst, SQInteger recv_reg, SQInteger key_reg, SQInteger val_reg) {
    sync_ci_ip(vm, cur_clo, ip);
    SQObjectPtr *stack = &vm->_stack._vals[stackbase];
    SQObjectPtr &recv = stack[recv_reg];
    SQObjectPtr &key = stack[key_reg];
    SQObjectPtr &val = stack[val_reg];
    if(sq_type(recv) == OT_TABLE && !_table(recv)->_jit_epoch_guard) {
        SQObjectPtr *slot = _table(recv)->GetRawSlot(key);
        if(slot) {
            *slot = val;
            if(dst != 255) stack[dst] = val;
            return 1;
        }
    }
    if(!vm->Set(recv, key, val, recv_reg)) return 0;
    stack = &vm->_stack._vals[stackbase];
    if(dst != 255) stack[dst] = stack[val_reg];
    return 1;
}

static SQInteger gen_newslot(SQVM *vm, SQClosure *cur_clo, SQInteger stackbase, SQInteger ip,
                             SQInteger dst, SQInteger recv_reg, SQInteger key_reg, SQInteger val_reg) {
    sync_ci_ip(vm, cur_clo, ip);
    SQObjectPtr *stack = &vm->_stack._vals[stackbase];
    // The receiver can acquire a delegate after this function compiles.
    // Let the VM resolve _newslot for missing keys and _delslot even on hits.
    if(sq_type(stack[recv_reg]) == OT_TABLE && !_table(stack[recv_reg])->_delegate &&
       sq_type(stack[key_reg]) != OT_NULL) {
        _table(stack[recv_reg])->NewSlot(stack[key_reg], stack[val_reg]);
        if(dst != 255) stack[dst] = stack[val_reg];
        return 1;
    }
    if(!vm->NewSlot(stack[recv_reg], stack[key_reg], stack[val_reg], false)) return 0;
    stack = &vm->_stack._vals[stackbase];
    if(dst != 255) stack[dst] = stack[val_reg];
    return 1;
}

static SQInteger gen_delete(SQVM *vm, SQClosure *cur_clo, SQInteger stackbase, SQInteger ip,
                            SQInteger dst, SQInteger recv_reg, SQInteger key_reg) {
    sync_ci_ip(vm, cur_clo, ip);
    SQObjectPtr *stack = &vm->_stack._vals[stackbase];
    if(sq_type(stack[recv_reg]) == OT_TABLE && !_table(stack[recv_reg])->_delegate) {
        SQObjectPtr val;
        if(_table(stack[recv_reg])->Get(stack[key_reg], val)) {
            _table(stack[recv_reg])->Remove(stack[key_reg]);
            stack[dst] = val;
            return 1;
        }
    }
    SQObjectPtr res;
    if(!vm->DeleteSlot(stack[recv_reg], stack[key_reg], res)) return 0;
    stack = &vm->_stack._vals[stackbase];
    stack[dst] = res;
    return 1;
}

static SQInteger gen_exists(SQVM *vm, SQInteger stackbase, SQInteger dst, SQInteger recv_reg, SQInteger key_reg) {
    SQObjectPtr *stack = &vm->_stack._vals[stackbase];
    if(sq_type(stack[recv_reg]) == OT_TABLE) {
        SQInteger ex = _table(stack[recv_reg])->GetRawSlot(stack[key_reg]) != NULL ? 1 : 0;
        if(dst >= 0) stack[dst] = (ex != 0);
        return ex;
    }
    SQObjectPtr tmp;
    bool ex = vm->Get(stack[recv_reg], stack[key_reg], tmp, GET_FLAG_DO_NOT_RAISE_ERROR | GET_FLAG_RAW, DONT_FALL_BACK);
    if(dst >= 0) stack[dst] = ex;
    return ex ? 1 : 0;
}

static SQInteger gen_instanceof(SQVM *vm, SQClosure *cur_clo, SQInteger stackbase, SQInteger ip,
                                SQInteger dst, SQInteger cls_reg, SQInteger obj_reg) {
    sync_ci_ip(vm, cur_clo, ip);
    SQObjectPtr *stack = &vm->_stack._vals[stackbase];
    if(sq_type(stack[cls_reg]) != OT_CLASS) {
        vm->Raise_Error(_SC("cannot apply instanceof"));
        return 0;
    }
    bool ok = (sq_type(stack[obj_reg]) == OT_INSTANCE) && _instance(stack[obj_reg])->InstanceOf(_class(stack[cls_reg]));
    stack[dst] = ok;
    return 1;
}

static SQInteger gen_typeof(SQVM *vm, SQClosure *cur_clo, SQInteger stackbase, SQInteger ip,
                            SQInteger dst, SQInteger src_reg) {
    sync_ci_ip(vm, cur_clo, ip);
    SQObjectPtr *stack = &vm->_stack._vals[stackbase];
    SQObjectPtr res;
    if(!vm->TypeOf(stack[src_reg], res)) return 0;
    stack = &vm->_stack._vals[stackbase];
    stack[dst] = res;
    return 1;
}

static SQInteger gen_clone(SQVM *vm, SQClosure *cur_clo, SQInteger stackbase, SQInteger ip,
                           SQInteger dst, SQInteger src_reg) {
    sync_ci_ip(vm, cur_clo, ip);
    SQObjectPtr *stack = &vm->_stack._vals[stackbase];
    SQObjectPtr res;
    if(!vm->Clone(stack[src_reg], res)) return 0;
    stack = &vm->_stack._vals[stackbase];
    stack[dst] = res;
    return 1;
}

// A loop backedge can leave a boxed reference in a virtual register's physical slot.
static void gen_store_instance(SQObjectPtr *dst, SQInstance *instance) {
    *dst = instance;
}

static SQInstance *gen_alloc_inst(SQClass *cls) {
    return cls->CreateInstance();
}

static SQInteger gen_call_closure_direct(SQVM *vm, SQClosure *clo, SQInteger newbase, SQInteger nargs, SQObjectPtr *out, SQInteger target = -1);

static SQInteger gen_arith_slow(SQVM *vm, SQClosure *cur_clo, SQInteger stackbase, SQInteger ip,
                                SQInteger op, SQInteger dst, SQInteger lhs_reg, SQInteger rhs_reg) {
    sync_ci_ip(vm, cur_clo, ip);
    SQObjectPtr *stack = &vm->_stack._vals[stackbase];
    if(op == '+' && (sq_type(stack[lhs_reg]) == OT_STRING || sq_type(stack[rhs_reg]) == OT_STRING)) {
        return gen_str_concat(vm, &stack[dst], &stack[lhs_reg], &stack[rhs_reg]);
    }
    if(sq_type(stack[lhs_reg]) == OT_INSTANCE) {
        SQMetaMethod mt = (op == '+') ? MT_ADD : (op == '-') ? MT_SUB : (op == '*') ? MT_MUL : (op == '/') ? MT_DIV : MT_MODULO;
        SQObjectPtr &mm = _instance(stack[lhs_reg])->_class->_metamethods[mt];
        if(sq_type(mm) == OT_CLOSURE) {
            SQInteger mbase = vm->_top;
            vm->Push(stack[lhs_reg]);
            vm->Push(vm->_stack._vals[stackbase + rhs_reg]);
            SQObjectPtr res;
            SQInteger cr = gen_call_closure_direct(vm, _closure(mm), mbase, 2, &res);
            vm->Pop(2);
            if(cr == 0) return 0;
            vm->_stack._vals[stackbase + dst] = res;
            return 1;
        }
    }
    SQObjectPtr res;
    if(!vm->ARITH_OP((SQUnsignedInteger)op, res, stack[lhs_reg], stack[rhs_reg])) return 0;
    stack = &vm->_stack._vals[stackbase];
    stack[dst] = res;
    return 1;
}

static SQInteger gen_bitw_slow(SQVM *vm, SQClosure *cur_clo, SQInteger stackbase, SQInteger ip,
                               SQInteger op, SQInteger dst, SQInteger lhs_reg, SQInteger rhs_reg) {
    sync_ci_ip(vm, cur_clo, ip);
    SQObjectPtr *stack = &vm->_stack._vals[stackbase];
    SQObjectPtr res;
    if(!vm->BW_OP((SQUnsignedInteger)op, res, stack[lhs_reg], stack[rhs_reg])) return 0;
    stack = &vm->_stack._vals[stackbase];
    stack[dst] = res;
    return 1;
}

static SQInteger gen_neg_slow(SQVM *vm, SQClosure *cur_clo, SQInteger stackbase, SQInteger ip,
                              SQInteger dst, SQInteger src_reg) {
    sync_ci_ip(vm, cur_clo, ip);
    SQObjectPtr *stack = &vm->_stack._vals[stackbase];
    if(sq_type(stack[src_reg]) == OT_INSTANCE) {
        SQObjectPtr &mm = _instance(stack[src_reg])->_class->_metamethods[MT_UNM];
        if(sq_type(mm) == OT_CLOSURE) {
            SQInteger mbase = vm->_top;
            vm->Push(stack[src_reg]);
            SQObjectPtr res;
            SQInteger cr = gen_call_closure_direct(vm, _closure(mm), mbase, 1, &res);
            vm->Pop(1);
            if(cr == 0) return 0;
            vm->_stack._vals[stackbase + dst] = res;
            return 1;
        }
    }
    SQObjectPtr res;
    if(!vm->NEG_OP(res, stack[src_reg])) return 0;
    stack = &vm->_stack._vals[stackbase];
    stack[dst] = res;
    return 1;
}

static SQInteger gen_comparith(SQVM *vm, SQClosure *cur_clo, SQInteger stackbase, SQInteger ip,
                               SQInteger op, SQInteger dst, SQInteger self_reg, SQInteger key_reg, SQInteger rhs_reg) {
    sync_ci_ip(vm, cur_clo, ip);
    SQObjectPtr *stack = &vm->_stack._vals[stackbase];
    SQObjectPtr &self = stack[self_reg];
    SQObjectPtr &key = stack[key_reg];
    SQObjectPtr &rhs = stack[rhs_reg];
    // Fast path for instance numeric field compound assignment (e.g. this.x += dx, this._x *= inv)
    if(sq_type(self) == OT_INSTANCE && sq_type(key) == OT_STRING && sq_isnumeric(rhs)) {
        SQClass *cls = _instance(self)->_class;
        SQObjectPtr idx;
        if(cls->_members->Get(key, idx) && _isfield(idx)) {
            SQObjectPtr &field = _instance(self)->_values[_member_idx(idx)];
            if(sq_isnumeric(field)) {
                if(sq_type(field) == OT_INTEGER && sq_type(rhs) == OT_INTEGER && op != '/') {
                    SQInteger lv = _integer(field), rv = _integer(rhs), out_i = 0;
                    bool ok = true;
                    if(op == '+') out_i = (SQInteger)((SQUnsignedInteger)lv + (SQUnsignedInteger)rv);
                    else if(op == '-') out_i = (SQInteger)((SQUnsignedInteger)lv - (SQUnsignedInteger)rv);
                    else if(op == '*') out_i = (SQInteger)((SQUnsignedInteger)lv * (SQUnsignedInteger)rv);
                    else ok = false;
                    if(ok) {
                        field._unVal.nInteger = out_i;
                        if(dst != 255) stack[dst] = field;
                        return 1;
                    }
                } else if(op != '%') {
                    SQFloat lv = tofloat(field), rv = tofloat(rhs), out_f = 0.0;
                    if(op == '+') out_f = lv + rv;
                    else if(op == '-') out_f = lv - rv;
                    else if(op == '*') out_f = lv * rv;
                    else if(op == '/') out_f = lv / rv;
                    field._type = OT_FLOAT;
                    field._unVal.fFloat = out_f;
                    if(dst != 255) stack[dst] = field;
                    return 1;
                }
            }
        }
    }
    SQObjectPtr dummy;
    SQObjectPtr &target = (dst != 255) ? stack[dst] : dummy;
    if(!vm->DerefInc((SQUnsignedInteger)op, target, self, key, rhs, false, self_reg)) return 0;
    return 1;
}

static SQInteger gen_cmp_slow(SQVM *vm, SQClosure *cur_clo, SQInteger stackbase, SQInteger ip,
                              SQInteger cmp_op, SQInteger lhs_reg, SQInteger rhs_reg, SQInteger *out_bool) {
    sync_ci_ip(vm, cur_clo, ip);
    SQObjectPtr *stack = &vm->_stack._vals[stackbase];
    SQObjectPtr res;
    if(!vm->CMP_OP((CmpOP)cmp_op, stack[lhs_reg], stack[rhs_reg], res)) return 0;
    *out_bool = (sq_type(res) == OT_INTEGER) ? _integer(res) : (!SQVM::IsFalse(res) ? 1 : 0);
    return 1;
}

static SQInteger gen_eq_slow(SQVM *vm, SQClosure *cur_clo, SQInteger stackbase, SQInteger ip,
                             SQInteger is_ne, SQInteger lhs_reg, SQInteger rhs_arg, SQInteger is_lit, SQInteger *out_bool) {
    sync_ci_ip(vm, cur_clo, ip);
    SQObjectPtr *stack = &vm->_stack._vals[stackbase];
    const SQObjectPtr &lhs = stack[lhs_reg];
    const SQObjectPtr &rhs = is_lit ? cur_clo->_function->_literals[rhs_arg] : stack[rhs_arg];
    bool eq = false;
    if(!SQVM::IsEqual(lhs, rhs, eq)) return 0;
    *out_bool = (is_ne ? !eq : eq) ? 1 : 0;
    return 1;
}

static SQInteger gen_is_truthy(SQObjectPtr *slot) {
    return SQVM::IsFalse(*slot) ? 0 : 1;
}

static SQInteger gen_foreach(SQVM *vm, SQClosure *cur_clo, SQInteger stackbase, SQInteger ip,
                             SQInteger obj_reg, SQInteger idx_reg) {
    sync_ci_ip(vm, cur_clo, ip);
    SQObjectPtr *stack = &vm->_stack._vals[stackbase];
    int jump = 0;
    if(!vm->FOREACH_OP(stack[obj_reg], stack[idx_reg], stack[idx_reg + 1], stack[idx_reg + 2], idx_reg, 2, jump)) {
        return 0; // error
    }
    if(jump == 0) return 3; // generator -> enter _OP_POSTFOREACH at ip+1
    if(jump == 2) return 2; // finished -> exit loop at ip+1+sarg1
    return 1;               // continue -> skip _OP_POSTFOREACH to ip+2
}

static SQInteger gen_postforeach(SQVM *vm, SQInteger stackbase, SQInteger obj_reg) {
    SQObjectPtr &o = vm->_stack._vals[stackbase + obj_reg];
    if(sq_type(o) == OT_GENERATOR && _generator(o)->_state == SQGenerator::eDead) return 1;
    return 0;
}

static SQInteger gen_prepcall(SQVM *vm, SQClosure *cur_clo, SQInteger stackbase, SQInteger ip,
                              SQInteger fn_reg, SQInteger key_arg, SQInteger recv_reg, SQInteger this_reg, SQInteger is_k) {
    sync_ci_ip(vm, cur_clo, ip);
    SQObjectPtr *stack = &vm->_stack._vals[stackbase];
    const SQObjectPtr &key = is_k ? cur_clo->_function->_literals[key_arg] : stack[key_arg];
    const SQObjectPtr &recv = stack[recv_reg];
    SQObjectPtr fn;
    if(is_k && sq_type(recv) == OT_INSTANCE && sq_type(key) == OT_STRING) {
        SQClass *cls = _instance(recv)->_class;
        SQObjectPtr idx;
        if(cls->_members->Get(key, idx)) {
            if(_ismethod(idx)) fn = cls->_methods[_member_idx(idx)].val;
            else fn = _realval(_instance(recv)->_values[_member_idx(idx)]);
            stack[this_reg] = recv;
            stack[fn_reg] = fn;
            return 1;
        }
    }
    if(!vm->Get(recv, key, fn, 0, recv_reg)) return 0;
    stack = &vm->_stack._vals[stackbase];
    stack[this_reg] = stack[recv_reg];
    stack[fn_reg] = fn;
    return 1;
}

// Cold epilogue for inline fast direct call when callee did not take the fast return path
// (either st != SQ_JIT_NATIVE_RETURNED, or vm->_openouters != NULL).
// Inline fast push already owns a reference on ci->_closure.
static SQInteger gen_direct_call_epilogue(SQVM *vm, SQClosure *clo, SQInteger newbase, SQInteger nargs,
                                          SQInteger st, SQObjectPtr *out) {
    if(st == SQ_JIT_NATIVE_RETURNED) {
        vm->LeaveFrame();
        return 1;
    }
    if(st == SQ_JIT_NATIVE_ERROR) {
        vm->LeaveFrame();
        return 0;
    }
    if(st == SQ_JIT_NATIVE_SUSPENDED) {
        return 2;
    }
    if(st == SQ_JIT_NATIVE_SIDE_EXIT) {
        SQFunctionProto *fp = clo->_function;
        SQInteger resume_ip = _integer(*out);
        if(resume_ip != -2) {
            vm->ci->_ip = &fp->_instructions[resume_ip];
        }
        if(sqjit_context(_ss(vm)).trace) {
            SQFunctionProto *efp = fp;
            SQInteger eip = resume_ip;
            if(resume_ip == -2 && vm->ci && sq_type(vm->ci->_closure) == OT_CLOSURE) {
                efp = _closure(vm->ci->_closure)->_function;
                eip = (SQInteger)(vm->ci->_ip - efp->_instructions);
            }
            int op_code = (eip >= 0 && eip < efp->_ninstructions) ? (int)efp->_instructions[eip].op : -1;
            const SQChar *lit_s = _SC("");
            if(eip >= 0 && eip < efp->_ninstructions && (op_code == _OP_GETK || op_code == _OP_PREPCALLK)) {
                SQInteger li = efp->_instructions[eip]._arg1;
                if(li >= 0 && li < efp->_nliterals && sq_type(efp->_literals[li]) == OT_STRING) lit_s = _stringval(efp->_literals[li]);
            }
            int recv_t = (eip >= 0 && eip < efp->_ninstructions) ? (int)sq_type(vm->_stack._vals[vm->_stackbase + efp->_instructions[eip]._arg2]) : -1;
            scprintf(_SC("[sqjit] direct side-exit proto '%s' (inner '%s') ip %lld op=%d key='%s' recv_t=0x%x ep=%llu (count=%lld, gen=%lld, fb_ver=%lld/%lld)\n"),
                sqjit_diag_proto_name(fp), sqjit_diag_proto_name(efp), (long long)eip, op_code, lit_s, recv_t, (unsigned long long)_ss(vm)->_jit_class_epoch,
                (long long)(fp->_jit ? fp->_jit->_side_exit_count + 1 : 0),
                (long long)(fp->_jit ? fp->_jit->_compile_gen : 0),
                (long long)(fp->_jit && fp->_jit->_feedback ? fp->_jit->_feedback->version : -1),
                (long long)(fp->_jit ? fp->_jit->_compiled_fb_version : -1));
        }
        sqjit_record_side_exit(fp);
        SQInteger old_traps = vm->_suspended_traps;
        SQBool old_root = vm->_suspended_root;
        vm->_suspended_traps = 0;
        vm->_suspended_root = SQTrue;
        // Mark the callee frame (which may have inlined child frames above it if -2) as root!
        // Find the callee frame at depth matching newbase, or current ci if not -2.
        if(resume_ip == -2) {
            // Walk down to the frame we pushed for clo (whose stackbase == newbase): mark it as root!
            SQInteger sb = vm->_stackbase;
            for(SQInteger c = vm->_callsstacksize - 1; c >= 0; --c) {
                if(sb == newbase) {
                    vm->_callsstack[c]._root = SQTrue;
                    break;
                }
                sb -= vm->_callsstack[c]._prevstkbase;
            }
            vm->_suspended_root = vm->ci->_root;
        }
        SQObjectPtr dummy;
        bool ok = vm->Execute(dummy, 0, 0, *out, SQFalse, SQVM::ET_RESUME_VM);
        vm->_suspended_traps = old_traps;
        vm->_suspended_root = old_root;
        if(!ok) return 0;
        if(vm->_suspended) return 2;
        return 1;
    }
    // SQ_JIT_NATIVE_GUARD_FAILED
    vm->LeaveFrame();
    SQObjectPtr clo_obj(clo);
    if(!vm->Call(clo_obj, nargs, newbase, *out, SQFalse)) return 0;
    if(vm->_suspended) return 2;
    return 1;
}

static SQInteger gen_call_closure_direct(SQVM *vm, SQClosure *clo, SQInteger newbase, SQInteger nargs, SQObjectPtr *out, SQInteger target) {
    if((vm->_nnativecalls + 1) > MAX_NATIVE_CALLS) {
        vm->Raise_Error(_SC("Native stack overflow"));
        return 0;
    }
    struct NativeCallDepthGuard {
        SQInteger *depth;
        explicit NativeCallDepthGuard(SQInteger *d) : depth(d) { ++(*depth); }
        ~NativeCallDepthGuard() { --(*depth); }
    } depth_guard(&vm->_nnativecalls);

    SQFunctionProto *fp = clo->_function;
    SQJitProto *jit = fp->_jit;
    SQInteger min_args = fp->_nparameters - fp->_ndefaultparams;
    if(jit && jit->_entry && !vm->_debughook && !clo->_env && !fp->_varparams &&
       nargs >= min_args && nargs <= fp->_nparameters && jit->_entry->_direct_entry) {
        SQJitNative *nat = jit->_entry;
        SQInteger newtop = newbase + fp->_stacksize;
        if(!vm->EnterFrame(newbase, newtop, false)) return 0;
        if(nargs < fp->_nparameters) {
            SQInteger first_def = fp->_nparameters - fp->_ndefaultparams;
            for(SQInteger p = nargs; p < fp->_nparameters; ++p) {
                vm->_stack._vals[newbase + p] = clo->_defaultparams[p - first_def];
            }
        }
        vm->ci->_closure = clo;
        vm->ci->_literals = fp->_literals;
        vm->ci->_ip = fp->_instructions;
        vm->ci->_target = (SQInt32)target;
        SQJitDirectFn dfn = (SQJitDirectFn)nat->_direct_entry;
        SQInteger st = dfn(vm, clo, newbase, out);
        if(st == SQ_JIT_NATIVE_RETURNED) {
            SQJitContext &ctx = sqjit_context(vm->_sharedstate);
            if(ctx.collect_stats) {
                ctx.Diagnostics().total.proto_exec_successes++;
                SQJitDiagProtoStats *de = sqjit_diag_get_proto(fp);
                if(de) de->exec_successes++;
            }
            vm->LeaveFrame();
            return 1;
        }
        if(st == SQ_JIT_NATIVE_ERROR) {
            vm->LeaveFrame();
            return 0;
        }
        if(st == SQ_JIT_NATIVE_SUSPENDED) {
            return 2;
        }
        if(st == SQ_JIT_NATIVE_SIDE_EXIT) {
            SQInteger resume_ip = _integer(*out);
            if(resume_ip != -2) {
                vm->ci->_ip = &fp->_instructions[resume_ip];
            }
            if(sqjit_context(_ss(vm)).trace) {
                scprintf(_SC("[sqjit] call-direct side-exit proto '%s' ip %lld (count=%lld, gen=%lld, fb_ver=%lld/%lld)\n"),
                    sqjit_diag_proto_name(fp), (long long)resume_ip,
                    (long long)(jit->_side_exit_count + 1),
                    (long long)jit->_compile_gen,
                    (long long)(jit->_feedback ? jit->_feedback->version : -1),
                    (long long)jit->_compiled_fb_version);
            }
            sqjit_record_side_exit(fp);
            SQInteger old_traps = vm->_suspended_traps;
            SQBool old_root = vm->_suspended_root;
            vm->_suspended_traps = 0;
            vm->_suspended_root = SQTrue;
            if(resume_ip == -2) {
                SQInteger sb = vm->_stackbase;
                for(SQInteger c = vm->_callsstacksize - 1; c >= 0; --c) {
                    if(sb == newbase) {
                        vm->_callsstack[c]._root = SQTrue;
                        break;
                    }
                    sb -= vm->_callsstack[c]._prevstkbase;
                }
                vm->_suspended_root = vm->ci->_root;
            }
            SQObjectPtr dummy;
            bool ok = vm->Execute(dummy, 0, 0, *out, SQFalse, SQVM::ET_RESUME_VM);
            vm->_suspended_traps = old_traps;
            vm->_suspended_root = old_root;
            if(!ok) return 0;
            if(vm->_suspended) return 2;
            return 1;
        }
        vm->LeaveFrame();
    }
    if(jit && jit->_entry && !jit->_entry->_requires_vm_frame && !vm->_debughook &&
       sqjit_try_execute_closure(vm, clo, &vm->_stack._vals[newbase], nargs, *out)) {
        return 1;
    }
    SQObjectPtr clo_obj(clo);
    if(!vm->Call(clo_obj, nargs, newbase, *out, SQFalse)) return 0;
    if(vm->_suspended) return 2;
    return 1;
}

static SQInteger gen_call_general(SQVM *vm, SQClosure *cur_clo, SQInteger stackbase, SQInteger ip,
                                  SQInteger dst, SQInteger fn_reg, SQInteger base_reg, SQInteger nargs,
                                  SQObjectPtr *extra_out) {
    vm->ci->_ip = &cur_clo->_function->_instructions[ip + 1];
    SQObjectPtr *stack = &vm->_stack._vals[stackbase];
    SQObjectPtr clo = stack[fn_reg];
    SQInteger newbase = stackbase + base_reg;
    SQObjectPtr res;
    switch(sq_type(clo)) {
    case OT_CLOSURE: {
        SQInteger target = (dst == 255) ? -1 : dst;
        SQInteger cr = gen_call_closure_direct(vm, _closure(clo), newbase, nargs, &res, target);
        if(cr == 0) return 0;
        if(cr == 2) { if(extra_out) *extra_out = res; return 2; }
        if(dst != 255) vm->_stack._vals[stackbase + dst] = res;
        return 1;
    }
    case OT_NATIVECLOSURE: {
        SQNativeClosure *nc = _nativeclosure(clo);
        if(nargs == 1 && nc->IsLengthFor(sq_type(stack[base_reg]))) {
            const SQObjectPtr &self = stack[base_reg];
            if(sq_type(self) == OT_ARRAY) { if(dst != 255) stack[dst] = _array(self)->Size(); return 1; }
            if(sq_type(self) == OT_STRING) { if(dst != 255) stack[dst] = _string(self)->_len; return 1; }
            if(sq_type(self) == OT_TABLE) { if(dst != 255) stack[dst] = _table(self)->CountUsed(); return 1; }
        } else if(nargs == 2 && sq_nativeclosure_is_array_append(nc) && sq_type(stack[base_reg]) == OT_ARRAY) {
            _array(stack[base_reg])->Append(stack[base_reg + 1]);
            if(dst != 255) stack[dst] = stack[base_reg];
            return 1;
        } else if(nargs == 1 && sq_nativeclosure_is_default_tostring(nc) && sq_type(stack[base_reg]) == OT_INTEGER) {
            if(dst != 255) gen_int_tostring(vm, &stack[dst], _integer(stack[base_reg]));
            return 1;
        } else if(nc->_leaf && !vm->_debughook && !nc->_env && nc->_nparamscheck == nargs) {
            bool tc_ok = true;
            const SQIntVec &tc = nc->_typecheck;
            SQInteger tcsz = (SQInteger)tc.size();
            for(SQInteger i = 0; i < tcsz; ++i) {
                if(tc._vals[i] != -1 && !(sq_type(stack[base_reg + i]) & tc._vals[i])) {
                    tc_ok = false;
                    break;
                }
            }
            if(tc_ok) {
                SQObject lres; lres._type = OT_NULL; lres._unVal.raw = 0;
                const SQChar *err = NULL;
                SQRESULT st = nc->_leaf(nc->_leaf_context,
                    static_cast<const SQObject *>(&stack[base_reg]), nargs, sizeof(SQObjectPtr), &lres, &err);
                if(SQ_SUCCEEDED(st) && (lres._type == OT_NULL || lres._type == OT_INTEGER ||
                                        lres._type == OT_FLOAT || lres._type == OT_BOOL)) {
                    if(dst != 255) stack[dst] = lres;
                    return 1;
                }
            }
        }
        bool suspend = false, tailcall = false;
        SQInteger target = (dst == 255) ? -1 : dst;
        if(!vm->CallNative(nc, nargs, newbase, res, (SQInt32)target, suspend, tailcall)) return 0;
        if(suspend) {
            vm->_suspended = SQTrue;
            vm->_suspended_target = target;
            vm->_suspended_root = vm->ci->_root;
            // A handler in the caller also handles a throw on wakeup.
            // Suspend() only permits the outer Execute activation here.
            vm->_suspended_traps = vm->_etraps.size();
            if(extra_out) *extra_out = res;
            return 2;
        }
        if(tailcall) {
            return 3;
        }
        if(dst != 255) vm->_stack._vals[stackbase + dst] = res;
        return 1;
    }
    case OT_CLASS: {
        SQObjectPtr inst, ctor;
        if(!vm->CreateClassInstance(_class(clo), inst, ctor)) return 0;
        if(sq_type(ctor) != OT_NULL) {
            vm->_stack._vals[newbase] = inst;
            SQObjectPtr dummy;
            if(sq_type(ctor) == OT_CLOSURE) {
                if(!gen_call_closure_direct(vm, _closure(ctor), newbase, nargs, &dummy)) return 0;
            } else if(!vm->Call(ctor, nargs, newbase, dummy, SQFalse)) {
                return 0;
            }
        }
        if(dst != 255) vm->_stack._vals[stackbase + dst] = inst;
        return 1;
    }
    default: {
        if(!vm->Call(clo, nargs, newbase, res, SQFalse)) return 0;
        if(vm->_suspended) { if(extra_out) *extra_out = res; return 2; }
        if(dst != 255) vm->_stack._vals[stackbase + dst] = res;
        return 1;
    }
    }
}

static SQInteger gen_throw_err(SQVM *vm, SQInteger stackbase, SQInteger err_reg) {
    vm->_lasterror = vm->_stack._vals[stackbase + err_reg];
    return SQ_JIT_NATIVE_ERROR;
}

// Cold deopt helpers for reconstructing inlined callee frames onto VM's CallInfo stack!
static void gen_deopt_inline_push(SQVM *vm, SQInteger callee_sbase, SQClosure *callee_clo,
                                  SQInteger call_dst, SQInteger callee_ip) {
    SQFunctionProto *fp = callee_clo->_function;
    vm->EnterFrame(callee_sbase, callee_sbase + fp->_stacksize, false);
    vm->ci->_closure = callee_clo;
    vm->ci->_literals = fp->_literals;
    vm->ci->_ip = &fp->_instructions[callee_ip];
    vm->ci->_target = (call_dst == 255) ? -1 : (SQInt32)call_dst;
}

static void gen_deopt_inline_tail(SQVM *vm, SQInteger parent_sbase, SQInteger callee_sbase,
                                  SQClosure *callee_clo, SQInteger callee_ip) {
    SQFunctionProto *fp = callee_clo->_function;
    SQInteger ss = fp->_stacksize;
    std::vector<SQObjectPtr> saved((size_t)ss);
    for(SQInteger r = 0; r < ss; ++r) {
        saved[(size_t)r] = vm->_stack._vals[callee_sbase + r];
        vm->_stack._vals[callee_sbase + r].Null();
    }
    SQInteger last_top = vm->_top;
    if(vm->_openouters) vm->CloseOuters(&vm->_stack._vals[parent_sbase]);
    vm->EnterFrame(parent_sbase, parent_sbase + ss, true);
    for(SQInteger r = 0; r < ss; ++r) {
        vm->_stack._vals[parent_sbase + r] = saved[(size_t)r];
    }
    if(last_top > vm->_top) {
        for(SQInteger k = vm->_top; k <= last_top && k < (SQInteger)vm->_stack.size(); ++k) {
            vm->_stack._vals[k].Null();
        }
    }
    vm->ci->_closure = callee_clo;
    vm->ci->_literals = fp->_literals;
    vm->ci->_ip = &fp->_instructions[callee_ip];
}

// ---------------- Flow-Sensitive Per-IP Representation Analysis ----------------

enum FlowType : uint8_t {
    FT_UNDEF = 0,
    FT_INT   = 1,
    FT_FLOAT = 2,
    FT_BOOL  = 3,
    FT_BOXED = 4
};

static inline bool is_unboxed(FlowType t) { return t == FT_INT || t == FT_FLOAT || t == FT_BOOL; }

static inline SQObjectType sq_type_of_ft(FlowType t) {
    switch(t) {
    case FT_INT:   return OT_INTEGER;
    case FT_FLOAT: return OT_FLOAT;
    case FT_BOOL:  return OT_BOOL;
    default:       return OT_NULL;
    }
}

static inline FlowType ft_of_mask(uint16_t mask) {
    if(mask == SQ_FB_INT) return FT_INT;
    if(mask == SQ_FB_FLOAT) return FT_FLOAT;
    if(mask == SQ_FB_BOOL) return FT_BOOL;
    return FT_BOXED;
}

static inline FlowType ft_join(FlowType a, FlowType b) {
    if(a == FT_UNDEF) return b;
    if(b == FT_UNDEF) return a;
    return (a == b) ? a : FT_BOXED;
}

struct PolyShape {
    SQClass *cls;
    int32_t field_idx;
    uint16_t val_types;
    bool is_method;
    PolyShape(SQClass *c = nullptr, int32_t f = -1, uint16_t vt = 0, bool m = false)
        : cls(c), field_idx(f), val_types(vt), is_method(m) {}
};

struct CallSiteSpec {
    enum Kind { CS_GENERAL = 0, CS_LEN, CS_APPEND, CS_TOFLOAT, CS_TOINT, CS_TOSTR,
                CS_METHOD_DIRECT, CS_CLOSURE_PROTO_DIRECT, CS_NATIVE_MATH, CS_CLASS_CONSTRUCT };
    enum MathOp {
        MO_NONE = 0,
        MO_SQRT, MO_SIN, MO_COS, MO_TAN, MO_ASIN, MO_ACOS, MO_ATAN,
        MO_EXP, MO_LOG, MO_LOG10, MO_FLOOR, MO_CEIL, MO_FABS, MO_TANH,
        MO_DEG2RAD, MO_RAD2DEG,
        MO_ATAN2, MO_POW, MO_HYPOT,
        MO_ABS_F, MO_MIN_F, MO_MAX_F, MO_CLAMP_F, MO_LERP,
        MO_ISFINITE, MO_ISNAN
    };
    Kind kind;
    SQInteger prep_ip;
    SQInteger recv_reg;
    std::vector<std::pair<SQClass *, SQClosure *>> targets; // for CS_METHOD_DIRECT / CS_CLASS_CONSTRUCT (cls, ctor)
    SQFunctionProto *target_proto;                          // for CS_CLOSURE_PROTO_DIRECT
    SQClosure *sample_closure;                              // for outer-type hints
    SQFUNCTION native_fn;                                   // for CS_NATIVE_MATH
    MathOp math_op;                                         // for CS_NATIVE_MATH
    SQClass *math_recv_cls;                                 // for CS_NATIVE_MATH with skipped prep on instance
    bool needs_epoch;
    CallSiteSpec(Kind k = CS_GENERAL, SQInteger p_ip = -1, SQInteger r_reg = -1,
                 std::vector<std::pair<SQClass *, SQClosure *>> t = {},
                 SQFunctionProto *tp = nullptr, SQClosure *sc = nullptr, bool ne = false,
                 SQFUNCTION nf = nullptr, MathOp mo = MO_NONE, SQClass *mrc = nullptr)
        : kind(k), prep_ip(p_ip), recv_reg(r_reg), targets(std::move(t)),
          target_proto(tp), sample_closure(sc), native_fn(nf), math_op(mo), math_recv_cls(mrc), needs_epoch(ne) {}
};

static bool proto_opcodes_supported(SQFunctionProto *p, bool allow_closure_op) {
    if(!p || p->_bgenerator || p->_ninstructions <= 0 || p->_ninstructions > 256 ||
       p->_stacksize <= 0 || p->_stacksize > 255) return false;
    const SQInteger N = p->_ninstructions;
    for(SQInteger ip = 0; ip < N; ++ip) {
        const auto &ins = p->_instructions[ip];
        auto op = ins.op;
        if(op == _OP_YIELD || op == _OP_RESUME || op == _OP_PUSHTRAP || op == _OP_POPTRAP ||
           op == _OP_INC || op == _OP_PINC || op == _OP_NEWSLOTA ||
           op > _OP_CLOSE) {
            return false;
        }
        if(!allow_closure_op && (op == _OP_CLOSURE || op == _OP_CLOSE)) return false;
        if(op == _OP_CLOSURE && ins._arg2 != 255 && ins._arg2 >= p->_stacksize) return false;
        if(op == _OP_JMP || op == _OP_JZ || op == _OP_JCMP || op == _OP_AND || op == _OP_OR) {
            SQInteger t = ip + 1 + ins._arg1;
            if(t < 0 || t >= N) return false;
            if(op != _OP_JMP && ip + 1 >= N) return false;
        } else if(op == _OP_FOREACH) {
            SQInteger t = ip + 1 + ins._arg1;
            if(t < 0 || t >= N || ip + 2 >= N) return false;
        } else if(op == _OP_POSTFOREACH) {
            SQInteger t = ip + ins._arg1;
            if(t < 0 || t >= N || ip + 1 >= N) return false;
        }
    }
    return true;
}

// Forward-analyzed per-proto compilation plan (reusable for root AND inlined callees!).
struct ProtoPlan {
    SQFunctionProto *p = nullptr;
    SQClosure *sample_clo = nullptr;
    SQBytecodeAnalysis analysis;
    std::vector<std::vector<PolyShape>> member_shapes;
    std::vector<SQObjectPtr> member_const_keys;
    std::vector<bool> skip_key_load;
    std::vector<SQInteger> set_key_load_ip; // for _OP_SET with skipped key load
    std::vector<CallSiteSpec> call_specs;
    std::vector<bool> skip_prep;
    std::vector<SQInteger> deopt_redirect; // if >= 0, a deopt at ip redirects to this earlier ip (e.g. skipped PREPCALLK)
    struct TypeofEqSpec {
        SQInteger src_reg = -1;
        SQInteger typeof_ip = -1;
        SQObjectType expected_ot = OT_NULL;
    };
    std::vector<TypeofEqSpec> typeof_eq;
    struct ArithMmSpec {
        SQClass *cls = nullptr;
        SQClosure *mm = nullptr;
    };
    std::vector<ArithMmSpec> arith_mm;
    std::vector<bool> reachable;
    std::vector<uint8_t> const_jz; // 0 = dynamic, 1 = always fallthrough, 2 = always jump
    std::vector<SQInteger> guard_class_outers; // outer indices guarded to hold OT_CLASS at entry/callsite
    std::vector<uint16_t> pred_count; // incoming reachable CFG edges per IP (entry ip 0 starts at 1)
    std::vector<bool> captured;
    std::vector<bool> param_written;
    std::vector<std::vector<FlowType>> in_ft;
    std::vector<std::vector<FlowType>> out_ft;
    std::vector<bool> ever_unboxed;
    std::vector<bool> boxed_written;
    FlowType ret_ft = FT_BOXED;
    bool uses_float = false;
    bool needs_epoch = false;
    bool has_non_inline_call = false;
};

static bool build_proto_plan(
    SQFunctionProto *p,
    SQObjectPtr *entry_stack,
    SQClosure *sample_clo,
    const std::vector<FlowType> *caller_arg_fts,
    std::vector<SQClass *> &tracked_classes,
    std::vector<SQFunctionProto *> &tracked_protos,
    ProtoPlan &plan,
    const std::vector<bool> *caller_arg_nulls = nullptr)
{
    plan.p = p;
    plan.sample_clo = sample_clo;
    if(!plan.analysis.Build(p->_instructions, p->_ninstructions, p->_stacksize)) return false;

    SQJitFeedback *fb = (p->_jit) ? p->_jit->_feedback : nullptr;
    SQSharedState *ss = p->_sharedstate;
    const SQInteger N = p->_ninstructions;
    const SQInteger S = p->_stacksize;

    auto register_class = [&](SQClass *cls) {
        if(!cls || !cls->_locked) return;
        cls->_jit_tracked = true;
        for(auto *ex : tracked_classes) if(ex == cls) return;
        tracked_classes.push_back(cls);
    };
    auto register_proto = [&](SQFunctionProto *fp) {
        if(!fp) return;
        fp->_jit_tracked = true;
        for(auto *ex : tracked_protos) if(ex == fp) return;
        tracked_protos.push_back(fp);
    };

    plan.member_shapes.assign(N, {});
    plan.member_const_keys.assign(N, SQObjectPtr());
    plan.skip_key_load.assign(N, false);
    plan.set_key_load_ip.assign(N, -1);
    plan.call_specs.assign(N, CallSiteSpec());
    plan.skip_prep.assign(N, false);
    plan.deopt_redirect.assign(N, -1);
    plan.typeof_eq.assign(N, {});
    plan.arith_mm.assign(N, {});

    // 0b. Monomorphic OT_INSTANCE operator metamethods (_OP_ADD/_SUB/_MUL/_DIV/_MOD)
    if(fb) {
        for(SQInteger ip = 0; ip < N && ip < (SQInteger)fb->sites.size(); ++ip) {
            const auto &i = p->_instructions[ip];
            SQMetaMethod mm_id = MT_LAST;
            if(i.op == _OP_ADD) mm_id = MT_ADD;
            else if(i.op == _OP_SUB) mm_id = MT_SUB;
            else if(i.op == _OP_MUL) mm_id = MT_MUL;
            else if(i.op == _OP_DIV) mm_id = MT_DIV;
            else if(i.op == _OP_MOD) mm_id = MT_MODULO;
            else continue;
            const auto &sf = fb->sites[ip];
            if(sf.lhs_types == SQ_FB_INSTANCE && sf.shape_count == 1 &&
               sq_type(sf.shapes[0].weak_class) == OT_WEAKREF &&
               sq_type(_weakref(sf.shapes[0].weak_class)->_obj) == OT_CLASS) {
                SQClass *cls = _class(_weakref(sf.shapes[0].weak_class)->_obj);
                if(cls->_locked && sq_type(cls->_metamethods[mm_id]) == OT_CLOSURE) {
                    SQClosure *mm_clo = _closure(cls->_metamethods[mm_id]);
                    SQFunctionProto *mfp = mm_clo->_function;
                    if(!mm_clo->_env && !mfp->_bgenerator && !mfp->_varparams &&
                       mfp->_nparameters == 2 && mfp->_ndefaultparams == 0) {
                        register_class(cls);
                        plan.arith_mm[ip].cls = cls;
                        plan.arith_mm[ip].mm = mm_clo;
                        plan.needs_epoch = true;
                    }
                }
            }
        }
    }

    // 0. Fuse _OP_TYPEOF dst, src + _OP_EQ/_OP_NE res, lit_str, dst, 1 when dst is dead after cmp
    for(SQInteger ip = 0; ip + 1 < N; ++ip) {
        const auto &ti = p->_instructions[ip];
        if(ti.op != _OP_TYPEOF) continue;
        SQInteger cmp_ip = ip + 1;
        while(cmp_ip < N && p->_instructions[cmp_ip].op == _OP_LINE && !plan.analysis.leaders[cmp_ip]) cmp_ip++;
        if(cmp_ip >= N || plan.analysis.leaders[cmp_ip]) continue;
        const auto &ci = p->_instructions[cmp_ip];
        if((ci.op == _OP_EQ || ci.op == _OP_NE) && ci._arg3 != 0 && ci._arg2 == ti._arg0 &&
           ci._arg1 >= 0 && ci._arg1 < p->_nliterals && sq_type(p->_literals[ci._arg1]) == OT_STRING) {
            bool dead_after = (ci._arg0 == ti._arg0) || (cmp_ip + 1 < N && !plan.analysis.live_in[cmp_ip + 1].test(ti._arg0));
            if(dead_after) {
                const SQChar *s = _stringval(p->_literals[ci._arg1]);
                SQObjectType eot = (SQObjectType)0;
                if(scstrcmp(s, _SC("array")) == 0) eot = OT_ARRAY;
                else if(scstrcmp(s, _SC("integer")) == 0) eot = OT_INTEGER;
                else if(scstrcmp(s, _SC("float")) == 0) eot = OT_FLOAT;
                else if(scstrcmp(s, _SC("string")) == 0) eot = OT_STRING;
                else if(scstrcmp(s, _SC("table")) == 0) eot = OT_TABLE;
                else if(scstrcmp(s, _SC("bool")) == 0) eot = OT_BOOL;
                else if(scstrcmp(s, _SC("null")) == 0) eot = OT_NULL;
                else if(scstrcmp(s, _SC("class")) == 0) eot = OT_CLASS;
                else if(scstrcmp(s, _SC("function")) == 0) eot = OT_CLOSURE;
                if(eot != (SQObjectType)0 && eot != OT_CLOSURE) { // OT_CLOSURE also matches OT_NATIVECLOSURE
                    plan.skip_key_load[ip] = true;
                    plan.typeof_eq[cmp_ip].src_reg = ti._arg1;
                    plan.typeof_eq[cmp_ip].typeof_ip = ip;
                    plan.typeof_eq[cmp_ip].expected_ot = eot;
                }
            }
        }
    }

    auto find_const_key = [&](SQInteger ip, SQInteger key_reg, SQObjectPtr &out_key, SQInteger &out_load_ip) -> bool {
        out_load_ip = -1;
        if(p->_instructions[ip].op == _OP_GETK) {
            SQInteger lidx = p->_instructions[ip]._arg1;
            if(lidx >= 0 && lidx < p->_nliterals && sq_type(p->_literals[lidx]) == OT_STRING) {
                out_key = p->_literals[lidx];
                return true;
            }
            return false;
        }
        SQInteger cur = ip - 1;
        while(cur >= 0) {
            if(plan.analysis.leaders[cur + 1]) return false;
            if(plan.analysis.facts[cur].writes.test(key_reg)) {
                const auto &ci = p->_instructions[cur];
                if(ci.op == _OP_LOAD && ci._arg0 == key_reg && ci._arg1 >= 0 && ci._arg1 < p->_nliterals &&
                   sq_type(p->_literals[ci._arg1]) == OT_STRING) {
                    out_key = p->_literals[ci._arg1];
                    out_load_ip = cur;
                    return true;
                }
                if(ci.op == _OP_DLOAD) {
                    if(ci._arg2 == key_reg && ci._arg3 >= 0 && ci._arg3 < p->_nliterals && sq_type(p->_literals[ci._arg3]) == OT_STRING) {
                        out_key = p->_literals[ci._arg3];
                        return true;
                    }
                    if(ci._arg0 == key_reg && ci._arg1 >= 0 && ci._arg1 < p->_nliterals && sq_type(p->_literals[ci._arg1]) == OT_STRING) {
                        out_key = p->_literals[ci._arg1];
                        return true;
                    }
                }
                return false;
            }
            --cur;
        }
        return false;
    };

    // 1. Member shapes (1..6-way polymorphic escaping SQInstance::_values[idx])
    for(SQInteger ip = 0; ip < N; ++ip) {
        const auto &i = p->_instructions[ip];
        if(i.op != _OP_GETK && i.op != _OP_GET && i.op != _OP_SET && i.op != _OP_COMPARITH) continue;
        SQObjectPtr const_key;
        SQInteger load_ip = -1;
        if(!find_const_key(ip, i._arg2, const_key, load_ip)) continue;
        if(fb && ip < (SQInteger)fb->sites.size()) {
            const auto &sf = fb->sites[ip];
            if(sf.shape_count > 0 && sf.shape_count <= SQ_JIT_FB_MAX_POLY) {
                bool ok = true;
                std::vector<PolyShape> ps;
                for(uint8_t k = 0; k < sf.shape_count; ++k) {
                    const auto &se = sf.shapes[k];
                    if(se.is_method || sq_type(se.weak_class) != OT_WEAKREF) { ok = false; break; }
                    const SQObject &co = _weakref(se.weak_class)->_obj;
                    if(sq_type(co) != OT_CLASS) { ok = false; break; }
                    SQClass *cls = _class(co);
                    SQObjectPtr midx;
                    if(!cls->_locked || !cls->_members->Get(const_key, midx) || _ismethod(midx) ||
                       (int32_t)_member_idx(midx) != se.member_index ||
                       se.member_index < 0 || se.member_index >= (SQInteger)cls->_defaultvalues.size()) { ok = false; break; }
                    // Note: In Squirrel, SQInstance::Get/Set always checks _class->_members BEFORE
                    // invoking MT_GET/MT_SET metamethods, so a locked class member hit never calls _get/_set.
                    ps.push_back(PolyShape(cls, se.member_index, se.val_types, false));
                    register_class(cls);
                }
                if(ok && !ps.empty()) {
                    plan.member_shapes[ip] = std::move(ps);
                    plan.member_const_keys[ip] = const_key;
                }
            }
        }
        if(plan.member_shapes[ip].empty() && i.op == _OP_GETK) {
            const SQMemberCache *mcp = p->MemberCacheAt(ip);
            if(mcp && mcp->_kind == SQ_MEMBER_CACHE_INSTANCE_FIELD && sq_type(mcp->_owner) == OT_CLASS) {
                SQClass *cls = _class(mcp->_owner);
                if(cls->_locked && mcp->_index >= 0 && mcp->_index < (SQInteger)cls->_defaultvalues.size()) {
                    uint16_t vt = sqjit_type_mask_of(sq_type(cls->_defaultvalues[mcp->_index].val));
                    plan.member_shapes[ip].push_back(PolyShape(cls, (int32_t)mcp->_index, vt, false));
                    plan.member_const_keys[ip] = const_key;
                    register_class(cls);
                }
            }
        }
        // Check dead constant-key _OP_LOAD elision for direct _OP_SET AND _OP_GET!
        if(!plan.member_shapes[ip].empty() && (i.op == _OP_SET || i.op == _OP_GET) && load_ip >= 0) {
            SQInteger kreg = i._arg2;
            bool safe = true;
            for(SQInteger at = load_ip + 1; at < ip; ++at) {
                if(plan.analysis.facts[at].reads.test(kreg) || plan.analysis.facts[at].writes.test(kreg)) {
                    safe = false; break;
                }
            }
            if(i.op == _OP_SET) {
                if(safe && ip + 1 < N && plan.analysis.live_in[ip + 1].test(kreg)) safe = false;
                if(safe && kreg == i._arg1) safe = false;
                if(safe && kreg == i._arg3) safe = false;
            } else {
                // _OP_GET: safe if kreg is overwritten by dst (kreg == i._arg0) OR dead after ip!
                if(safe && kreg == i._arg1) safe = false;
                if(safe && kreg != i._arg0 && ip + 1 < N && plan.analysis.live_in[ip + 1].test(kreg)) safe = false;
            }
            if(safe) {
                plan.skip_key_load[load_ip] = true;
                plan.set_key_load_ip[ip] = load_ip;
            }
        }
    }

    // 2. Call-site specialization (builtins, 1..6-way polymorphic methods, proto-monomorphic closures)
    auto lit_is_str = [&](SQInteger lidx, const char *s, size_t n) -> bool {
        if(lidx < 0 || lidx >= p->_nliterals || sq_type(p->_literals[lidx]) != OT_STRING) return false;
        SQString *ls = _string(p->_literals[lidx]);
        return (size_t)ls->_len == n && std::memcmp(ls->_val, s, n) == 0;
    };

    plan.needs_epoch = !plan.member_shapes.empty();
    bool any_shape = false;
    for(const auto &ms : plan.member_shapes) if(!ms.empty()) { any_shape = true; break; }
    plan.needs_epoch = any_shape;

    for(SQInteger ip = 0; ip < N; ++ip) {
        const auto &i = p->_instructions[ip];
        if(i.op != _OP_CALL && i.op != _OP_TAILCALL) continue;
        SQInteger prep = ip - 1;
        while(prep >= 0) {
            if(plan.analysis.leaders[prep + 1]) { prep = -1; break; }
            if(plan.analysis.facts[prep].writes.test(i._arg1)) break;
            if(plan.analysis.facts[prep].writes.test(i._arg2)) { prep = -1; break; }
            --prep;
        }
        bool matched = false;
        bool prep_can_skip = false;
        bool prep_dead_after = false;
        if(prep >= 0) {
            const auto &pi = p->_instructions[prep];
            SQObjectPtr prep_key;
            SQInteger prep_kload = -1;
            bool has_const_prep = false;
            if(pi.op == _OP_PREPCALLK && pi._arg1 >= 0 && pi._arg1 < p->_nliterals && sq_type(p->_literals[pi._arg1]) == OT_STRING) {
                prep_key = p->_literals[pi._arg1];
                has_const_prep = true;
            } else if(pi.op == _OP_PREPCALL && find_const_key(prep, pi._arg1, prep_key, prep_kload) && sq_type(prep_key) == OT_STRING) {
                has_const_prep = true;
            }
            auto key_is_str = [&](const char *s, size_t n) -> bool {
                if(sq_type(prep_key) != OT_STRING) return false;
                SQString *ls = _string(prep_key);
                return (size_t)ls->_len == n && std::memcmp(ls->_val, s, n) == 0;
            };
            if(has_const_prep && pi._arg0 == i._arg1 && pi._arg3 == i._arg2 && pi._arg0 != pi._arg3) {
                bool safe_between = true;
                bool can_skip_prep = true;
                for(SQInteger at = prep + 1; at < ip; ++at) {
                    const auto &ai = p->_instructions[at];
                    if(plan.analysis.facts[at].reads.test(pi._arg0) || plan.analysis.facts[at].reads.test(pi._arg3) ||
                       plan.analysis.facts[at].writes.test(pi._arg0) || plan.analysis.facts[at].writes.test(pi._arg3)) {
                        safe_between = false; can_skip_prep = false; break;
                    }
                    // Allow skipping _OP_PREPCALLK/_OP_PREPCALL when intervening ops are pure side-effect-free
                    // arg computations that don't clobber any register live at `prep` (any deopt between
                    // `prep` and `ip` safely redirects back to `prep` to replay PREPCALLK in the interpreter!).
                    bool pure_no_deopt = (ai.op == _OP_LINE || ai.op == _OP_LOAD || ai.op == _OP_DLOAD ||
                                          ai.op == _OP_LOADINT || ai.op == _OP_LOADFLOAT ||
                                          ai.op == _OP_LOADBOOL || ai.op == _OP_LOADNULLS ||
                                          ai.op == _OP_MOVE || ai.op == _OP_DMOVE);
                    bool pure_replayable = pure_no_deopt;
                    if(!pure_replayable) {
                        if(ai.op == _OP_GETK && !plan.member_shapes[at].empty()) {
                            pure_replayable = true;
                        } else if(ai.op == _OP_NEG) {
                            pure_replayable = (fb && at < (SQInteger)fb->sites.size() &&
                                               fb->sites[at].lhs_types != 0 &&
                                               (fb->sites[at].lhs_types & ~(SQ_FB_INT | SQ_FB_FLOAT)) == 0);
                        } else if((ai.op == _OP_ADD || ai.op == _OP_SUB || ai.op == _OP_MUL || ai.op == _OP_DIV) &&
                                  plan.arith_mm[at].cls == nullptr) {
                            pure_replayable = (fb && at < (SQInteger)fb->sites.size() &&
                                               fb->sites[at].lhs_types != 0 && fb->sites[at].rhs_types != 0 &&
                                               ((fb->sites[at].lhs_types | fb->sites[at].rhs_types) & ~(SQ_FB_INT | SQ_FB_FLOAT)) == 0);
                        }
                    }
                    bool clobbers_live_at_prep = false;
                    if(pure_replayable && !pure_no_deopt) {
                        for(SQInteger r = 0; r < S; ++r) {
                            if(plan.analysis.facts[at].writes.test(r) && plan.analysis.live_in[prep].test(r)) {
                                clobbers_live_at_prep = true; break;
                            }
                        }
                    }
                    if(!pure_replayable || clobbers_live_at_prep || plan.analysis.facts[at].writes.test(pi._arg2)) {
                        can_skip_prep = false;
                    }
                }
                bool dead_after = true;
                if(ip + 1 < N && i.op == _OP_CALL) {
                    if(plan.analysis.live_in[ip + 1].test(pi._arg0) && pi._arg0 != i._arg0) dead_after = false;
                    if(plan.analysis.live_in[ip + 1].test(pi._arg3) && pi._arg3 != i._arg0) dead_after = false;
                }
                prep_can_skip = can_skip_prep;
                prep_dead_after = dead_after;
                if(can_skip_prep && dead_after && i.op == _OP_CALL) {
                    if(i._arg3 == 1 && key_is_str("len", 3)) {
                        SQObjectPtr slen_val;
                        bool arr_ok = sq_type(ss->_array_len_closure) == OT_NATIVECLOSURE &&
                                      _nativeclosure(ss->_array_len_closure)->IsLengthFor(OT_ARRAY);
                        bool str_ok = _table(ss->_string_default_delegate)->GetStr(_SC("len"), 3, slen_val) &&
                                      sq_type(slen_val) == OT_NATIVECLOSURE &&
                                      _nativeclosure(slen_val)->IsLengthFor(OT_STRING);
                        if(arr_ok && str_ok) {
                            plan.call_specs[ip] = CallSiteSpec(CallSiteSpec::CS_LEN, prep, pi._arg2, {}, nullptr, nullptr, true);
                            plan.skip_prep[prep] = true; plan.needs_epoch = true; matched = true;
                        }
                    } else if(i._arg3 == 2 && key_is_str("append", 6) &&
                              sq_type(ss->_array_append_closure) == OT_NATIVECLOSURE &&
                              sq_nativeclosure_is_array_append(_nativeclosure(ss->_array_append_closure))) {
                        plan.call_specs[ip] = CallSiteSpec(CallSiteSpec::CS_APPEND, prep, pi._arg2, {}, nullptr, nullptr, true);
                        plan.skip_prep[prep] = true; plan.needs_epoch = true; matched = true;
                    } else if(i._arg3 == 1 && key_is_str("tofloat", 7)) {
                        SQObjectPtr val;
                        if(_table(ss->_number_default_delegate)->GetStr(_SC("tofloat"), 7, val) && sq_type(val) == OT_NATIVECLOSURE) {
                            plan.call_specs[ip] = CallSiteSpec(CallSiteSpec::CS_TOFLOAT, prep, pi._arg2, {}, nullptr, nullptr, true);
                            plan.skip_prep[prep] = true; plan.needs_epoch = true; matched = true;
                        }
                    } else if(i._arg3 == 1 && key_is_str("tointeger", 9)) {
                        SQObjectPtr val;
                        if(_table(ss->_number_default_delegate)->GetStr(_SC("tointeger"), 9, val) && sq_type(val) == OT_NATIVECLOSURE) {
                            plan.call_specs[ip] = CallSiteSpec(CallSiteSpec::CS_TOINT, prep, pi._arg2, {}, nullptr, nullptr, true);
                            plan.skip_prep[prep] = true; plan.needs_epoch = true; matched = true;
                        }
                    } else if(i._arg3 == 1 && key_is_str("tostring", 8)) {
                        SQObjectPtr val;
                        if(_table(ss->_number_default_delegate)->GetStr(_SC("tostring"), 8, val) &&
                           sq_type(val) == OT_NATIVECLOSURE && sq_nativeclosure_is_default_tostring(_nativeclosure(val))) {
                            plan.call_specs[ip] = CallSiteSpec(CallSiteSpec::CS_TOSTR, prep, pi._arg2, {}, nullptr, nullptr, true);
                            plan.skip_prep[prep] = true; plan.needs_epoch = true; matched = true;
                        }
                    }
                }
                if(!matched && safe_between && dead_after && fb && ip < (SQInteger)fb->sites.size()) {
                    const auto &sf = fb->sites[ip];
                    if(sf.call_count > 0 && sf.call_count <= SQ_JIT_FB_MAX_POLY) {
                        std::vector<std::pair<SQClass *, SQClosure *>> targs;
                        bool ok = true;
                        for(uint8_t k = 0; k < sf.call_count; ++k) {
                            const auto &ce = sf.calls[k];
                            if(sq_type(ce.weak_target) != OT_WEAKREF || sq_type(ce.weak_class) != OT_WEAKREF) { ok = false; break; }
                            const SQObject &to = _weakref(ce.weak_target)->_obj;
                            const SQObject &co = _weakref(ce.weak_class)->_obj;
                            if(sq_type(to) != OT_CLOSURE || sq_type(co) != OT_CLASS) { ok = false; break; }
                            SQClass *cls = _class(co);
                            SQClosure *tc = _closure(to);
                            SQInteger min_args = tc->_function->_nparameters - tc->_function->_ndefaultparams;
                            if(!cls->_locked || tc->_env || tc->_function->_bgenerator || tc->_function->_varparams ||
                               i._arg3 < min_args || i._arg3 > tc->_function->_nparameters) { ok = false; break; }
                            targs.push_back({cls, tc});
                            register_class(cls);
                        }
                        if(ok && !targs.empty()) {
                            if(can_skip_prep) {
                                plan.call_specs[ip] = CallSiteSpec(CallSiteSpec::CS_METHOD_DIRECT, prep, pi._arg2, std::move(targs), nullptr, nullptr, true);
                                plan.skip_prep[prep] = true;
                            } else {
                                plan.call_specs[ip] = CallSiteSpec(CallSiteSpec::CS_METHOD_DIRECT, ip, pi._arg3, std::move(targs), nullptr, nullptr, true);
                            }
                            plan.needs_epoch = true; matched = true;
                        }
                    }
                }
            }
        }
        // Check proto-monomorphic closure call or native math call (even when called from inside a class method where recv is `this`!)
        if(!matched && fb && ip < (SQInteger)fb->sites.size()) {
            const auto &sf = fb->sites[ip];
            if(sf.call_count == 1 && sq_type(sf.calls[0].weak_target) == OT_WEAKREF) {
                const SQObject &to = _weakref(sf.calls[0].weak_target)->_obj;
                if(sq_type(to) == OT_CLOSURE) {
                    SQClosure *tc = _closure(to);
                    SQFunctionProto *tfp = tc->_function;
                    SQInteger min_args = tfp->_nparameters - tfp->_ndefaultparams;
                    if(!tc->_env && !tfp->_bgenerator && !tfp->_varparams &&
                       i._arg3 >= min_args && i._arg3 <= tfp->_nparameters) {
                        register_proto(tfp);
                        plan.call_specs[ip] = CallSiteSpec(CallSiteSpec::CS_CLOSURE_PROTO_DIRECT, -1, -1, {}, tfp, tc, false);
                        matched = true;
                    }
                } else if(sq_type(to) == OT_NATIVECLOSURE && (i.op == _OP_CALL || i.op == _OP_TAILCALL)) {
                    SQNativeClosure *nc = _nativeclosure(to);
                    if(!nc->_env && nc->_function) {
                        CallSiteSpec::MathOp mo = CallSiteSpec::MO_NONE;
                        SQInteger expected_nargs = -1;
                        const SQNativeMathSpec *ms = sq_native_math_spec(nc->_function);
                        if(ms) {
                            expected_nargs = ms->nargs + 1;
                            switch(ms->kind) {
                            case SQ_NATIVE_MATH_SQRT:  mo = CallSiteSpec::MO_SQRT; break;
                            case SQ_NATIVE_MATH_SIN:   mo = CallSiteSpec::MO_SIN; break;
                            case SQ_NATIVE_MATH_COS:   mo = CallSiteSpec::MO_COS; break;
                            case SQ_NATIVE_MATH_TAN:   mo = CallSiteSpec::MO_TAN; break;
                            case SQ_NATIVE_MATH_ASIN:  mo = CallSiteSpec::MO_ASIN; break;
                            case SQ_NATIVE_MATH_ACOS:  mo = CallSiteSpec::MO_ACOS; break;
                            case SQ_NATIVE_MATH_ATAN:  mo = CallSiteSpec::MO_ATAN; break;
                            case SQ_NATIVE_MATH_EXP:   mo = CallSiteSpec::MO_EXP; break;
                            case SQ_NATIVE_MATH_LOG:   mo = CallSiteSpec::MO_LOG; break;
                            case SQ_NATIVE_MATH_LOG10: mo = CallSiteSpec::MO_LOG10; break;
                            case SQ_NATIVE_MATH_FLOOR: mo = CallSiteSpec::MO_FLOOR; break;
                            case SQ_NATIVE_MATH_CEIL:  mo = CallSiteSpec::MO_CEIL; break;
                            case SQ_NATIVE_MATH_FABS:  mo = CallSiteSpec::MO_FABS; break;
                            case SQ_NATIVE_MATH_ATAN2: mo = CallSiteSpec::MO_ATAN2; break;
                            case SQ_NATIVE_MATH_POW:   mo = CallSiteSpec::MO_POW; break;
                            default: break;
                            }
                        } else {
                            int ek = sq_stdmath_extra_kind(nc->_function);
                            switch(ek) {
                            case 1:  mo = CallSiteSpec::MO_ABS_F;    expected_nargs = 2; break;
                            case 2:  mo = CallSiteSpec::MO_MIN_F;    expected_nargs = 3; break;
                            case 3:  mo = CallSiteSpec::MO_MAX_F;    expected_nargs = 3; break;
                            case 4:  mo = CallSiteSpec::MO_CLAMP_F;  expected_nargs = 4; break;
                            case 5:  mo = CallSiteSpec::MO_LERP;     expected_nargs = 4; break;
                            case 6:  mo = CallSiteSpec::MO_DEG2RAD;  expected_nargs = 2; break;
                            case 7:  mo = CallSiteSpec::MO_RAD2DEG;  expected_nargs = 2; break;
                            case 8:  mo = CallSiteSpec::MO_TANH;     expected_nargs = 2; break;
                            case 9:  mo = CallSiteSpec::MO_HYPOT;    expected_nargs = 3; break;
                            case 10: mo = CallSiteSpec::MO_ISFINITE; expected_nargs = 2; break;
                            case 11: mo = CallSiteSpec::MO_ISNAN;    expected_nargs = 2; break;
                            default: break;
                            }
                        }
                        if(mo != CallSiteSpec::MO_NONE && i._arg3 == expected_nargs) {
                            // If preceded by a skippable _OP_PREPCALLK that resolves in roottable, elide the lookup!
                            SQInteger skip_p = -1;
                            SQInteger m_rreg = -1;
                            SQClass *m_rcls = nullptr;
                            bool m_epoch = false;
                            if(prep >= 0 && prep_can_skip && prep_dead_after) {
                                const auto &pi = p->_instructions[prep];
                                SQTable *rt = nullptr;
                                if(sample_clo && sample_clo->_root && sq_type(sample_clo->_root->_obj) == OT_TABLE) {
                                    rt = _table(sample_clo->_root->_obj);
                                } else if(sq_type(ss->_root_vm) == OT_THREAD &&
                                          sq_type(_thread(ss->_root_vm)->_roottable) == OT_TABLE) {
                                    rt = _table(_thread(ss->_root_vm)->_roottable);
                                }
                                if(rt && pi.op == _OP_PREPCALLK && pi._arg2 == 0 &&
                                   pi._arg1 >= 0 && pi._arg1 < p->_nliterals &&
                                   sq_type(p->_literals[pi._arg1]) == OT_STRING) {
                                    SQObjectPtr rval;
                                    if(rt->Get(p->_literals[pi._arg1], rval) &&
                                       sq_type(rval) == OT_NATIVECLOSURE && _nativeclosure(rval)->_function == nc->_function) {
                                        SQClass *rcls = nullptr;
                                        if(sq_type(sf.calls[0].weak_class) == OT_WEAKREF &&
                                           sq_type(_weakref(sf.calls[0].weak_class)->_obj) == OT_CLASS) {
                                            rcls = _class(_weakref(sf.calls[0].weak_class)->_obj);
                                        } else if(entry_stack && sq_type(entry_stack[0]) == OT_INSTANCE) {
                                            rcls = _instance(entry_stack[0])->_class;
                                        } else {
                                            for(SQInteger mip = 0; mip < N && !rcls; ++mip) {
                                                if(plan.member_shapes[mip].size() == 1) {
                                                    const auto &mi = p->_instructions[mip];
                                                    if((mi.op == _OP_GETK && mi._arg2 == 0) ||
                                                       ((mi.op == _OP_GET || mi.op == _OP_SET) && mi._arg1 == 0)) {
                                                        rcls = plan.member_shapes[mip][0].cls;
                                                    }
                                                }
                                            }
                                        }
                                        if(rcls) {
                                            SQObjectPtr dummy_idx;
                                            if(rcls->_locked &&
                                               rcls->MtGetIgnoresString() &&
                                               !rcls->_members->Get(p->_literals[pi._arg1], dummy_idx)) {
                                                register_class(rcls);
                                                rt->_jit_epoch_guard = true;
                                                skip_p = prep; m_rreg = pi._arg2; m_rcls = rcls; m_epoch = true;
                                                plan.skip_prep[prep] = true; plan.needs_epoch = true;
                                            }
                                        }
                                    }
                                }
                            }
                            plan.call_specs[ip] = CallSiteSpec(CallSiteSpec::CS_NATIVE_MATH, skip_p, m_rreg, {},
                                                               nullptr, nullptr, m_epoch, nc->_function, mo, m_rcls);
                            matched = true;
                        }
                    }
                } else if(sq_type(to) == OT_CLASS && (i.op == _OP_CALL || i.op == _OP_TAILCALL)) {
                    SQClass *cls = _class(to);
                    SQObjectPtr ctor_obj;
                    if(cls->_locked && cls->GetConstructor(ctor_obj) && sq_type(ctor_obj) == OT_CLOSURE) {
                        SQClosure *ctor = _closure(ctor_obj);
                        SQFunctionProto *cfp = ctor->_function;
                        SQInteger min_args = cfp->_nparameters - cfp->_ndefaultparams;
                        if(!ctor->_env && !cfp->_bgenerator && !cfp->_varparams &&
                           i._arg3 >= min_args && i._arg3 <= cfp->_nparameters) {
                            register_class(cls);
                            SQInteger skip_p = -1;
                            SQInteger c_rreg = -1;
                            SQClass *c_rcls = nullptr;
                            if(prep >= 0 && prep_can_skip && prep_dead_after) {
                                const auto &pi = p->_instructions[prep];
                                SQTable *rt = nullptr;
                                if(sample_clo && sample_clo->_root && sq_type(sample_clo->_root->_obj) == OT_TABLE) {
                                    rt = _table(sample_clo->_root->_obj);
                                } else if(sq_type(ss->_root_vm) == OT_THREAD &&
                                          sq_type(_thread(ss->_root_vm)->_roottable) == OT_TABLE) {
                                    rt = _table(_thread(ss->_root_vm)->_roottable);
                                }
                                if(rt && pi.op == _OP_PREPCALLK && pi._arg2 == 0 &&
                                   pi._arg1 >= 0 && pi._arg1 < p->_nliterals &&
                                   sq_type(p->_literals[pi._arg1]) == OT_STRING) {
                                    SQObjectPtr rval;
                                    if(rt->Get(p->_literals[pi._arg1], rval) &&
                                       sq_type(rval) == OT_CLASS && _class(rval) == cls) {
                                        SQClass *rcls = nullptr;
                                        if(sq_type(sf.calls[0].weak_class) == OT_WEAKREF &&
                                           sq_type(_weakref(sf.calls[0].weak_class)->_obj) == OT_CLASS) {
                                            rcls = _class(_weakref(sf.calls[0].weak_class)->_obj);
                                        } else if(entry_stack && sq_type(entry_stack[0]) == OT_INSTANCE) {
                                            rcls = _instance(entry_stack[0])->_class;
                                        } else {
                                            for(SQInteger mip = 0; mip < N && !rcls; ++mip) {
                                                if(plan.member_shapes[mip].size() == 1) {
                                                    const auto &mi = p->_instructions[mip];
                                                    if((mi.op == _OP_GETK && mi._arg2 == 0) ||
                                                       ((mi.op == _OP_GET || mi.op == _OP_SET) && mi._arg1 == 0)) {
                                                        rcls = plan.member_shapes[mip][0].cls;
                                                    }
                                                }
                                            }
                                        }
                                        if(rcls) {
                                            SQObjectPtr dummy_idx;
                                            if(rcls->_locked && rcls->MtGetIgnoresString() &&
                                               !rcls->_members->Get(p->_literals[pi._arg1], dummy_idx)) {
                                                register_class(rcls);
                                                rt->_jit_epoch_guard = true;
                                                skip_p = prep; c_rreg = pi._arg2; c_rcls = rcls;
                                                plan.skip_prep[prep] = true;
                                            }
                                        }
                                    }
                                }
                            }
                            plan.call_specs[ip] = CallSiteSpec(CallSiteSpec::CS_CLASS_CONSTRUCT, skip_p, c_rreg,
                                                               {{cls, ctor}}, cfp, ctor, true, nullptr,
                                                               CallSiteSpec::MO_NONE, c_rcls);
                            plan.needs_epoch = true;
                            matched = true;
                        }
                    }
                }
            }
        }
        if(prep >= 0 && plan.skip_prep[prep]) {
            for(SQInteger at = prep + 1; at < ip; ++at) {
                plan.deopt_redirect[at] = prep;
            }
        }
    }

    // 3. Captured locals & parameter write detection
    plan.captured.assign(S, false);
    for(SQInteger f = 0; f < p->_nfunctions; ++f) {
        if(sq_type(p->_functions[f]) == OT_FUNCPROTO) {
            SQFunctionProto *sub = _funcproto(p->_functions[f]);
            for(SQInteger oi = 0; oi < sub->_noutervalues; ++oi) {
                if(sub->_outervalues[oi]._type == otLOCAL && sq_type(sub->_outervalues[oi]._src) == OT_INTEGER) {
                    SQInteger slot = _integer(sub->_outervalues[oi]._src);
                    if(slot >= 0 && slot < S) plan.captured[slot] = true;
                }
            }
        }
    }
    plan.param_written.assign(S, false);
    for(SQInteger ip = 0; ip < N; ++ip) {
        for(SQInteger r = 0; r < p->_nparameters && r < S; ++r) {
            if(plan.analysis.facts[ip].writes.test(r)) plan.param_written[r] = true;
        }
    }

    // 4. Flow-sensitive per-IP scalar type propagation!
    plan.in_ft.assign(N, std::vector<FlowType>(S, FT_UNDEF));
    plan.out_ft.assign(N, std::vector<FlowType>(S, FT_UNDEF));

    auto lit_ft = [&](SQInteger lidx) -> FlowType {
        if(lidx < 0 || lidx >= p->_nliterals) return FT_BOXED;
        return ft_of_mask(sqjit_type_mask_of(sq_type(p->_literals[lidx])));
    };

    // Initial entry state at ip = 0:
    plan.in_ft[0][0] = FT_BOXED;
    for(SQInteger a = 1; a < p->_nparameters && a < S; ++a) {
        if(plan.captured[a]) {
            plan.in_ft[0][a] = FT_BOXED;
        } else if(caller_arg_fts && a < (SQInteger)caller_arg_fts->size()) {
            FlowType cft = (*caller_arg_fts)[a];
            if(is_unboxed(cft)) plan.in_ft[0][a] = cft;
            else if(fb && a < (SQInteger)fb->param_types.size() && fb->param_types[a])
                plan.in_ft[0][a] = ft_of_mask(fb->param_types[a]);
            else plan.in_ft[0][a] = FT_BOXED;
        } else if(fb && a < (SQInteger)fb->param_types.size() && fb->param_types[a]) {
            plan.in_ft[0][a] = ft_of_mask(fb->param_types[a]);
        } else if(entry_stack) {
            plan.in_ft[0][a] = ft_of_mask(sqjit_type_mask_of(sq_type(entry_stack[a])));
        } else {
            plan.in_ft[0][a] = FT_BOXED;
        }
    }
    for(SQInteger r = p->_nparameters; r < S; ++r) plan.in_ft[0][r] = FT_BOXED;

    auto set_out = [&](std::vector<FlowType> &out, SQInteger r, FlowType t) {
        if(r < 0 || r >= S) return;
        out[r] = plan.captured[r] ? FT_BOXED : t;
    };

    auto propagate_edge = [&](const std::vector<FlowType> &src_out, SQInteger succ) -> bool {
        if(succ < 0 || succ >= N) return false;
        bool ch = false;
        for(SQInteger r = 0; r < S; ++r) {
            FlowType incoming = plan.analysis.live_in[succ].test(r) ? src_out[r] : FT_BOXED;
            if(incoming == FT_UNDEF) incoming = FT_BOXED;
            FlowType joined = ft_join(plan.in_ft[succ][r], incoming);
            if(joined != plan.in_ft[succ][r]) {
                plan.in_ft[succ][r] = joined;
                ch = true;
            }
        }
        return ch;
    };

    plan.reachable.assign(N, false);
    plan.const_jz.assign(N, 0);
    std::vector<int8_t> const_bool_at(N, -1); // -1 = unknown, 0 = false, 1 = true

    bool changed = true;
    for(int iter = 0; changed && iter < 32; ++iter) {
        changed = false;
        for(SQInteger ip = 0; ip < N; ++ip) {
            // Skip unreachable blocks until visited
            bool visited = (ip == 0);
            if(!visited) {
                for(SQInteger r = 0; r < S; ++r) if(plan.in_ft[ip][r] != FT_UNDEF) { visited = true; break; }
            }
            if(!visited) continue;
            plan.reachable[ip] = true;

            std::vector<FlowType> out = plan.in_ft[ip];
            for(SQInteger r = 0; r < S; ++r) if(out[r] == FT_UNDEF) out[r] = FT_BOXED;

            const auto &i = p->_instructions[ip];
            if(plan.skip_prep[ip] || plan.skip_key_load[ip]) {
                // Skipped instruction produces no live changes.
            } else {
                switch(i.op) {
                case _OP_LINE: case _OP_JMP: case _OP_JZ: case _OP_JCMP: case _OP_RETURN: case _OP_CLOSE: case _OP_THROW:
                    break;
                case _OP_LOADINT:   set_out(out, i._arg0, FT_INT); break;
                case _OP_LOADFLOAT: set_out(out, i._arg0, FT_FLOAT); break;
                case _OP_LOADBOOL:  set_out(out, i._arg0, FT_BOOL); break;
                case _OP_LOAD:      set_out(out, i._arg0, lit_ft(i._arg1)); break;
                case _OP_DLOAD:
                    set_out(out, i._arg0, lit_ft(i._arg1));
                    set_out(out, i._arg2, lit_ft(i._arg3));
                    break;
                case _OP_LOADNULLS:
                    for(SQInteger n = 0; n < i._arg1; ++n) set_out(out, i._arg0 + n, FT_BOXED);
                    break;
                case _OP_MOVE:  set_out(out, i._arg0, out[i._arg1]); break;
                case _OP_DMOVE: {
                    set_out(out, i._arg0, out[i._arg1]);
                    set_out(out, i._arg2, out[i._arg3]);
                    break;
                }
                case _OP_INCL: case _OP_PINCL:
                    if(out[i._arg1] == FT_INT) {
                        set_out(out, i._arg1, FT_INT);
                        if(i._arg0 != 255) set_out(out, i._arg0, FT_INT);
                    } else {
                        set_out(out, i._arg1, FT_BOXED);
                        if(i._arg0 != 255) set_out(out, i._arg0, FT_BOXED);
                    }
                    break;
                case _OP_NEG:
                    if(out[i._arg1] == FT_INT || out[i._arg1] == FT_FLOAT) set_out(out, i._arg0, out[i._arg1]);
                    else set_out(out, i._arg0, FT_BOXED);
                    break;
                case _OP_BITW: case _OP_BWNOT:
                    set_out(out, i._arg0, FT_INT);
                    break;
                case _OP_EQ: case _OP_NE: {
                    set_out(out, i._arg0, FT_BOOL);
                    bool is_ne = (i.op == _OP_NE);
                    if(plan.typeof_eq[ip].src_reg >= 0) {
                        FlowType sf = plan.in_ft[ip][plan.typeof_eq[ip].src_reg];
                        if(is_unboxed(sf)) {
                            bool matched = (sq_type_of_ft(sf) == plan.typeof_eq[ip].expected_ot);
                            const_bool_at[ip] = (is_ne ? !matched : matched) ? 1 : 0;
                        } else {
                            const_bool_at[ip] = -1;
                        }
                    } else if(caller_arg_nulls &&
                              i._arg2 >= 0 && i._arg2 < (SQInteger)caller_arg_nulls->size() &&
                              (*caller_arg_nulls)[i._arg2] && !plan.param_written[i._arg2] &&
                              ((i._arg3 != 0 && sq_type(p->_literals[i._arg1]) == OT_NULL) ||
                               (i._arg3 == 0 && ip > 0 && !plan.analysis.leaders[ip] &&
                                p->_instructions[ip - 1].op == _OP_LOADNULLS &&
                                p->_instructions[ip - 1]._arg0 == i._arg1 && p->_instructions[ip - 1]._arg1 >= 1))) {
                        const_bool_at[ip] = is_ne ? 0 : 1;
                    } else {
                        const_bool_at[ip] = -1;
                    }
                    break;
                }
                case _OP_NOT: case _OP_EXISTS:
                    set_out(out, i._arg0, FT_BOOL);
                    break;
                case _OP_INSTANCEOF: {
                    set_out(out, i._arg0, FT_BOOL);
                    const_bool_at[ip] = -1;
                    if(is_unboxed(out[i._arg2])) {
                        SQInteger pip = ip - 1;
                        while(pip >= 0 && !plan.analysis.leaders[pip + 1] && p->_instructions[pip].op == _OP_LINE) --pip;
                        if(pip >= 0 && !plan.analysis.leaders[pip + 1]) {
                            const auto &pi = p->_instructions[pip];
                            if(pi.op == _OP_GETOUTER && pi._arg0 == i._arg1 &&
                               sample_clo && pi._arg1 >= 0 && pi._arg1 < p->_noutervalues &&
                               sq_type(sample_clo->_outervalues[pi._arg1]) == OT_OUTER &&
                               _outer(sample_clo->_outervalues[pi._arg1])->_valptr &&
                               sq_type(*_outer(sample_clo->_outervalues[pi._arg1])->_valptr) == OT_CLASS) {
                                const_bool_at[ip] = 0;
                            } else if(pi.op == _OP_GETK && pi._arg0 == i._arg1 && pi._arg2 == 0 &&
                                      pi._arg1 >= 0 && pi._arg1 < p->_nliterals &&
                                      sq_type(p->_literals[pi._arg1]) == OT_STRING) {
                                SQTable *rt = nullptr;
                                if(sample_clo && sample_clo->_root && sq_type(sample_clo->_root->_obj) == OT_TABLE)
                                    rt = _table(sample_clo->_root->_obj);
                                else if(sq_type(ss->_root_vm) == OT_THREAD && sq_type(_thread(ss->_root_vm)->_roottable) == OT_TABLE)
                                    rt = _table(_thread(ss->_root_vm)->_roottable);
                                SQObjectPtr rval;
                                if(rt && rt->Get(p->_literals[pi._arg1], rval) && sq_type(rval) == OT_CLASS) {
                                    SQClass *rcls = nullptr;
                                    if(entry_stack && sq_type(entry_stack[0]) == OT_INSTANCE) rcls = _instance(entry_stack[0])->_class;
                                    else {
                                        for(SQInteger mip = 0; mip < N && !rcls; ++mip) {
                                            if(plan.member_shapes[mip].size() == 1) {
                                                const auto &mi = p->_instructions[mip];
                                                if((mi.op == _OP_GETK && mi._arg2 == 0) || ((mi.op == _OP_GET || mi.op == _OP_SET) && mi._arg1 == 0))
                                                    rcls = plan.member_shapes[mip][0].cls;
                                            }
                                        }
                                    }
                                    SQObjectPtr dummy;
                                    if(rcls && rcls->_locked && rcls->MtGetIgnoresString() &&
                                       !rcls->_members->Get(p->_literals[pi._arg1], dummy)) {
                                        register_class(rcls);
                                        rt->_jit_epoch_guard = true;
                                        plan.needs_epoch = true;
                                        const_bool_at[ip] = 0;
                                    }
                                }
                            }
                        }
                    }
                    break;
                }
                case _OP_CMP:
                    set_out(out, i._arg0, i._arg3 == CMP_3W ? FT_INT : FT_BOOL);
                    break;
                case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD: {
                    FlowType lt = out[i._arg2], rt = out[i._arg1];
                    if(lt == FT_INT && rt == FT_INT) {
                        set_out(out, i._arg0, FT_INT);
                    } else if((lt == FT_FLOAT || lt == FT_INT) && (rt == FT_FLOAT || rt == FT_INT) && i.op != _OP_MOD) {
                        set_out(out, i._arg0, FT_FLOAT);
                    } else if(fb && ip < (SQInteger)fb->sites.size()) {
                        uint16_t lm = (lt == FT_INT ? SQ_FB_INT : lt == FT_FLOAT ? SQ_FB_FLOAT : fb->sites[ip].lhs_types);
                        uint16_t rm = (rt == FT_INT ? SQ_FB_INT : rt == FT_FLOAT ? SQ_FB_FLOAT : fb->sites[ip].rhs_types);
                        if(lm == SQ_FB_INT && rm == SQ_FB_INT) set_out(out, i._arg0, FT_INT);
                        else if(i.op != _OP_MOD && i.op != _OP_DIV && lm && rm &&
                                ((lm | rm) & ~(SQ_FB_INT | SQ_FB_FLOAT)) == 0 && ((lm | rm) & SQ_FB_FLOAT))
                            set_out(out, i._arg0, FT_FLOAT);
                        else if(i.op == _OP_DIV && lm && rm &&
                                ((lm | rm) & ~(SQ_FB_INT | SQ_FB_FLOAT)) == 0 &&
                                (lm == SQ_FB_FLOAT || rm == SQ_FB_FLOAT))
                            set_out(out, i._arg0, FT_FLOAT);
                        else set_out(out, i._arg0, FT_BOXED);
                    } else {
                        set_out(out, i._arg0, FT_BOXED);
                    }
                    break;
                }
                case _OP_GETK: case _OP_GET: {
                    if(!plan.member_shapes[ip].empty()) {
                        uint16_t vm = 0;
                        for(const auto &ps : plan.member_shapes[ip]) vm |= ps.val_types;
                        set_out(out, i._arg0, vm ? ft_of_mask(vm) : FT_BOXED);
                    } else if(fb && ip < (SQInteger)fb->sites.size() && fb->sites[ip].res_types) {
                        set_out(out, i._arg0, ft_of_mask(fb->sites[ip].res_types));
                    } else {
                        set_out(out, i._arg0, FT_BOXED);
                    }
                    break;
                }
                case _OP_SET: case _OP_NEWSLOT:
                    if(i._arg0 != 255) set_out(out, i._arg0, out[i._arg3]);
                    break;
                case _OP_GETOUTER: {
                    if(sample_clo && i._arg1 >= 0 && i._arg1 < p->_noutervalues &&
                       sq_type(sample_clo->_outervalues[i._arg1]) == OT_OUTER &&
                       _outer(sample_clo->_outervalues[i._arg1])->_valptr) {
                        set_out(out, i._arg0, ft_of_mask(sqjit_type_mask_of(sq_type(*_outer(sample_clo->_outervalues[i._arg1])->_valptr))));
                    } else {
                        set_out(out, i._arg0, FT_BOXED);
                    }
                    break;
                }
                case _OP_SETOUTER:
                    if(i._arg0 != 255) set_out(out, i._arg0, out[i._arg2]);
                    break;
                case _OP_CALL: {
                    if(i._arg0 == 255) break;
                    const auto &cs = plan.call_specs[ip];
                    if(cs.kind == CallSiteSpec::CS_LEN || cs.kind == CallSiteSpec::CS_TOINT) {
                        set_out(out, i._arg0, FT_INT);
                    } else if(cs.kind == CallSiteSpec::CS_TOFLOAT) {
                        set_out(out, i._arg0, FT_FLOAT);
                    } else if(cs.kind == CallSiteSpec::CS_TOSTR || cs.kind == CallSiteSpec::CS_APPEND) {
                        set_out(out, i._arg0, FT_BOXED);
                    } else if(cs.kind == CallSiteSpec::CS_NATIVE_MATH) {
                        if(cs.math_op == CallSiteSpec::MO_ISFINITE || cs.math_op == CallSiteSpec::MO_ISNAN) {
                            set_out(out, i._arg0, FT_BOOL);
                        } else if(cs.math_op == CallSiteSpec::MO_ABS_F || cs.math_op == CallSiteSpec::MO_MIN_F ||
                                  cs.math_op == CallSiteSpec::MO_MAX_F || cs.math_op == CallSiteSpec::MO_CLAMP_F) {
                            bool all_int = (i._arg3 >= 2);
                            for(SQInteger a = 1; a < i._arg3; ++a) {
                                if(out[i._arg2 + a] != FT_INT) { all_int = false; break; }
                            }
                            set_out(out, i._arg0, all_int ? FT_INT : FT_FLOAT);
                        } else {
                            set_out(out, i._arg0, FT_FLOAT);
                        }
                    } else if(cs.kind == CallSiteSpec::CS_METHOD_DIRECT) {
                        uint16_t rm = 0;
                        for(const auto &t : cs.targets) {
                            SQJitFeedback *cfb = (t.second->_function->_jit) ? t.second->_function->_jit->_feedback : nullptr;
                            if(cfb && cfb->ret_types) rm |= cfb->ret_types;
                            else { rm = 0xFFFF; break; }
                        }
                        set_out(out, i._arg0, rm ? ft_of_mask(rm) : FT_BOXED);
                    } else if(cs.kind == CallSiteSpec::CS_CLOSURE_PROTO_DIRECT) {
                        SQJitFeedback *cfb = (cs.target_proto->_jit) ? cs.target_proto->_jit->_feedback : nullptr;
                        set_out(out, i._arg0, (cfb && cfb->ret_types) ? ft_of_mask(cfb->ret_types) : FT_BOXED);
                    } else if(fb && ip < (SQInteger)fb->sites.size() && fb->sites[ip].res_types) {
                        set_out(out, i._arg0, ft_of_mask(fb->sites[ip].res_types));
                    } else {
                        set_out(out, i._arg0, FT_BOXED);
                    }
                    break;
                }
                case _OP_AND: case _OP_OR:
                    // Fallthrough doesn't write arg0; short-circuit writes arg0 below!
                    break;
                default:
                    for(SQInteger r = 0; r < S; ++r)
                        if(plan.analysis.facts[ip].writes.test(r)) set_out(out, r, FT_BOXED);
                    break;
                }
            }

            plan.out_ft[ip] = out;

            // Propagate along CFG edges
            if(i.op == _OP_RETURN || i.op == _OP_TAILCALL || i.op == _OP_THROW) {
                continue;
            }
            if(i.op == _OP_JMP) {
                if(propagate_edge(out, ip + 1 + i._arg1)) changed = true;
            } else if(i.op == _OP_JZ) {
                uint8_t cjz = 0;
                if(ip > 0 && !plan.analysis.leaders[ip]) {
                    const auto &prev = p->_instructions[ip - 1];
                    if((prev.op == _OP_EQ || prev.op == _OP_NE || prev.op == _OP_INSTANCEOF) &&
                       prev._arg0 == i._arg0 && const_bool_at[ip - 1] >= 0) {
                        cjz = (const_bool_at[ip - 1] != 0) ? 1 : 2;
                    }
                }
                plan.const_jz[ip] = cjz;
                if(cjz == 1) {
                    if(propagate_edge(out, ip + 1)) changed = true;
                } else if(cjz == 2) {
                    if(propagate_edge(out, ip + 1 + i._arg1)) changed = true;
                } else {
                    if(propagate_edge(out, ip + 1)) changed = true;
                    if(propagate_edge(out, ip + 1 + i._arg1)) changed = true;
                }
            } else if(i.op == _OP_JCMP) {
                if(propagate_edge(out, ip + 1)) changed = true;
                if(propagate_edge(out, ip + 1 + i._arg1)) changed = true;
            } else if(i.op == _OP_FOREACH) {
                if(propagate_edge(out, ip + 1)) changed = true;
                if(propagate_edge(out, ip + 2)) changed = true;
                if(propagate_edge(out, ip + 1 + i._arg1)) changed = true;
            } else if(i.op == _OP_POSTFOREACH) {
                if(propagate_edge(out, ip + 1)) changed = true;
                if(propagate_edge(out, ip + i._arg1)) changed = true;
            } else if(i.op == _OP_AND || i.op == _OP_OR) {
                if(propagate_edge(out, ip + 1)) changed = true;
                std::vector<FlowType> sc_out = out;
                set_out(sc_out, i._arg0, out[i._arg2]);
                if(propagate_edge(sc_out, ip + 1 + i._arg1)) changed = true;
            } else {
                if(propagate_edge(out, ip + 1)) changed = true;
            }
        }
    }

    // Finalize folded _OP_INSTANCEOF class loads (skip dead _OP_GETK/_OP_GETOUTER and record outer class guards)
    for(SQInteger ip = 0; ip < N; ++ip) {
        if(!plan.reachable[ip] || p->_instructions[ip].op != _OP_INSTANCEOF) continue;
        if(ip + 1 < N && plan.const_jz[ip + 1] == 2) {
            const auto &i = p->_instructions[ip];
            SQInteger pip = ip - 1;
            while(pip >= 0 && !plan.analysis.leaders[pip + 1] && p->_instructions[pip].op == _OP_LINE) --pip;
            if(pip >= 0 && !plan.analysis.leaders[pip + 1]) {
                const auto &pi = p->_instructions[pip];
                bool dead_cls = (i._arg0 == i._arg1) || (ip + 1 < N && !plan.analysis.live_in[ip + 1].test(i._arg1));
                if(dead_cls && (pi.op == _OP_GETOUTER || pi.op == _OP_GETK) && pi._arg0 == i._arg1) {
                    plan.skip_key_load[pip] = true;
                    if(pi.op == _OP_GETOUTER) {
                        if(std::find(plan.guard_class_outers.begin(), plan.guard_class_outers.end(), (SQInteger)pi._arg1) ==
                           plan.guard_class_outers.end()) {
                            plan.guard_class_outers.push_back((SQInteger)pi._arg1);
                        }
                    }
                }
            }
        }
    }

    // Finalize unreachable blocks & compute ever_unboxed / ret_ft / uses_float
    plan.ever_unboxed.assign(S, false);
    plan.boxed_written.assign(S, false);
    FlowType rft = FT_UNDEF;
    for(SQInteger ip = 0; ip < N; ++ip) {
        for(SQInteger r = 0; r < S; ++r) {
            if(plan.in_ft[ip][r] == FT_UNDEF) plan.in_ft[ip][r] = FT_BOXED;
            if(plan.out_ft[ip][r] == FT_UNDEF) plan.out_ft[ip][r] = FT_BOXED;
            if(is_unboxed(plan.in_ft[ip][r]) || is_unboxed(plan.out_ft[ip][r])) plan.ever_unboxed[r] = true;
            if(plan.in_ft[ip][r] == FT_FLOAT || plan.out_ft[ip][r] == FT_FLOAT) plan.uses_float = true;
        }
        const auto &i = p->_instructions[ip];
        if(i.op == _OP_RETURN) {
            FlowType rt = (i._arg0 == 255) ? FT_BOXED : plan.in_ft[ip][i._arg1];
            rft = ft_join(rft, rt);
        } else if(i.op == _OP_TAILCALL) {
            const auto &cs = plan.call_specs[ip];
            FlowType rt = FT_BOXED;
            if(cs.kind == CallSiteSpec::CS_METHOD_DIRECT) {
                uint16_t rm = 0;
                for(const auto &t : cs.targets) {
                    SQJitFeedback *cfb = (t.second->_function->_jit) ? t.second->_function->_jit->_feedback : nullptr;
                    if(cfb && cfb->ret_types) rm |= cfb->ret_types;
                    else { rm = 0xFFFF; break; }
                }
                rt = rm ? ft_of_mask(rm) : FT_BOXED;
            } else if(cs.kind == CallSiteSpec::CS_CLOSURE_PROTO_DIRECT) {
                SQJitFeedback *cfb = (cs.target_proto->_jit) ? cs.target_proto->_jit->_feedback : nullptr;
                rt = (cfb && cfb->ret_types) ? ft_of_mask(cfb->ret_types) : FT_BOXED;
            } else if(cs.kind == CallSiteSpec::CS_NATIVE_MATH) {
                if(cs.math_op == CallSiteSpec::MO_ISFINITE || cs.math_op == CallSiteSpec::MO_ISNAN) rt = FT_BOOL;
                else if(cs.math_op == CallSiteSpec::MO_ABS_F || cs.math_op == CallSiteSpec::MO_MIN_F ||
                        cs.math_op == CallSiteSpec::MO_MAX_F || cs.math_op == CallSiteSpec::MO_CLAMP_F) {
                    bool all_int = (i._arg3 >= 2);
                    for(SQInteger a = 1; a < i._arg3; ++a) {
                        if(plan.in_ft[ip][i._arg2 + a] != FT_INT) { all_int = false; break; }
                    }
                    rt = all_int ? FT_INT : FT_FLOAT;
                } else {
                    rt = FT_FLOAT;
                }
            }
            rft = ft_join(rft, rt);
        }
        if(plan.call_specs[ip].kind == CallSiteSpec::CS_TOFLOAT ||
           plan.call_specs[ip].kind == CallSiteSpec::CS_NATIVE_MATH) plan.uses_float = true;
        if(fb && ip < (SQInteger)fb->sites.size() &&
           ((fb->sites[ip].lhs_types | fb->sites[ip].rhs_types | fb->sites[ip].res_types) & SQ_FB_FLOAT))
            plan.uses_float = true;
    }
    // Precompute which registers EVER receive a boxed/refcounted value anywhere in the proto!
    for(SQInteger ip = 0; ip < N; ++ip) {
        if(plan.skip_prep[ip] || plan.skip_key_load[ip]) continue;
        const auto &i = p->_instructions[ip];
        for(SQInteger r = 0; r < S; ++r) {
            if(plan.analysis.facts[ip].writes.test(r) && !is_unboxed(plan.out_ft[ip][r])) {
                plan.boxed_written[r] = true;
            }
        }
        // Calls may write boxed receiver/args into arg2..arg2+arg3-1
        if(i.op == _OP_CALL || i.op == _OP_TAILCALL) {
            for(SQInteger a = 0; a < i._arg3 && i._arg2 + a < S; ++a) {
                if(!is_unboxed(plan.in_ft[ip][i._arg2 + a])) plan.boxed_written[i._arg2 + a] = true;
            }
        }
    }
    for(SQInteger r = 0; r < p->_nparameters && r < S; ++r) {
        if(!is_unboxed(plan.in_ft[0][r])) plan.boxed_written[r] = true;
    }

    plan.pred_count.assign(N, 0);
    if(N > 0) plan.pred_count[0] = 1;
    auto add_pred = [&](SQInteger succ) {
        if(succ >= 0 && succ < N && plan.pred_count[succ] < 0xFFFF) plan.pred_count[succ]++;
    };
    for(SQInteger ip = 0; ip < N; ++ip) {
        if(!plan.reachable[ip]) continue;
        const auto &i = p->_instructions[ip];
        if(i.op == _OP_RETURN || i.op == _OP_TAILCALL || i.op == _OP_THROW) continue;
        if(i.op == _OP_JMP) {
            add_pred(ip + 1 + i._arg1);
        } else if(i.op == _OP_JZ) {
            if(plan.const_jz[ip] == 1) add_pred(ip + 1);
            else if(plan.const_jz[ip] == 2) add_pred(ip + 1 + i._arg1);
            else { add_pred(ip + 1); add_pred(ip + 1 + i._arg1); }
        } else if(i.op == _OP_JCMP || i.op == _OP_AND || i.op == _OP_OR) {
            add_pred(ip + 1);
            add_pred(ip + 1 + i._arg1);
        } else if(i.op == _OP_FOREACH) {
            add_pred(ip + 1);
            add_pred(ip + 2);
            add_pred(ip + 1 + i._arg1);
        } else if(i.op == _OP_POSTFOREACH) {
            add_pred(ip + 1);
            add_pred(ip + i._arg1);
        } else {
            add_pred(ip + 1);
        }
    }

    plan.ret_ft = (rft == FT_UNDEF) ? FT_BOXED : rft;
    for(SQInteger l = 0; l < p->_nliterals; ++l)
        if(sq_type(p->_literals[l]) == OT_FLOAT) plan.uses_float = true;

    return true;
}

// ---------------- Recursive LLVM Emitter (Root + Speculative Inlining) ----------------

struct GenEmitter {
    sqgi_llvm::ModuleBuilder &ir;
    LLVMContextRef c;
    LLVMBuilderRef b;
    LLVMBuilderRef ab; // positioned at start of entry_bb for allocas!
    LLVMTypeRef word, i32, i8, real, pointer, void_ty, tag_ty;
    LLVMValueRef fn;
    LLVMValueRef vm_p, root_clo_p, sbase_v, out_p;
    LLVMValueRef svals_alloca, tmp_bool, lres_alloca, call_res_alloca;
    LLVMBasicBlockRef err_bb, entry_guard_fail_bb;

    SQSharedState *ss;
    SQUnsignedInteger compiled_epoch;
    GenArtifact *artifact;
    std::vector<SQClass *> &tracked_classes;
    std::vector<SQFunctionProto *> &tracked_protos;
    bool global_needs_epoch;
    bool global_uses_float;
    SQInteger max_needed_slots;
    SQInteger total_inlined_insns;
    std::vector<SQFunctionProto *> active_protos;
    bool epoch_dirty; // true only after a non-inlined call or mutating helper that could bump _jit_class_epoch

    struct VInst {
        SQClass *cls = nullptr;
        std::vector<LLVMValueRef> field_tag;
        std::vector<LLVMValueRef> field_val;
    };
    std::vector<std::unique_ptr<VInst>> vinst_pool;

    struct FrameState {
        ProtoPlan plan;
        LLVMValueRef clo_v = nullptr;
        SQInteger slot_offset = 0;
        FrameState *parent = nullptr;
        SQInteger call_ip = -1;
        SQInteger call_dst = 255;
        SQInteger call_base_reg = 0;
        SQInteger call_nargs = 0;
        bool is_tailcall = false;
        std::vector<LLVMValueRef> uval;
        std::vector<SQInteger> alias_parent_slot; // >= 0 if read-only param aliased directly to parent's slot!
        std::vector<bool> dirty_boxed;            // any boxed slot written (must be nulled on exit)
        std::vector<bool> dirty_rc;               // slot may hold a refcounted value (needs rc dec on overwrite/exit)
        std::vector<VInst *> vinst;               // non-null if register holds a scalar-replaced virtual instance!
        std::vector<std::vector<VInst *>> block_in_vinst; // propagated virtual state for single-pred blocks
        std::vector<std::vector<VInst *>> join_vinst;     // PHI-merged virtual instances for forward join blocks!
        std::vector<SQClass *> known_inst_cls;    // non-null if register is already guarded OT_INSTANCE of this SQClass*
        std::vector<LLVMValueRef> known_inst_ptr; // cached SQInstance* for known_inst_cls[r]
        std::vector<std::vector<SQClass *>> block_in_kcls;
        std::vector<std::vector<LLVMValueRef>> block_in_kptr;
        std::vector<bool> block_in_ep_dirty;
        std::vector<LLVMBasicBlockRef> deopt_bbs;
        // For inlined return:
        LLVMBasicBlockRef ret_bb = nullptr;
        LLVMValueRef ret_uval = nullptr;
        LLVMValueRef ret_box_dst = nullptr; // caller's SQObjectPtr* if ret_ft == FT_BOXED
        VInst *ret_vinst = nullptr;         // caller-allocated virtual instance for uniform virtual return!
        // For inlined constructor (this is guaranteed to be known_this_inst / known_this_vinst of known_this_cls):
        SQClass *known_this_cls = nullptr;
        LLVMValueRef known_this_inst = nullptr;
        VInst *known_this_vinst = nullptr;
    };

    static bool is_virtualizable_class(SQClass *cls) {
        return cls && cls->_locked && cls->_all_scalar_defaults &&
               cls->_udsize == 0 && cls->_hook == NULL &&
               cls->_defaultvalues.size() <= 8;
    }

    VInst *alloc_vinst(SQClass *cls) {
        std::unique_ptr<VInst> vi(new VInst());
        vi->cls = cls;
        size_t nf = cls->_defaultvalues.size();
        vi->field_tag.resize(nf);
        vi->field_val.resize(nf);
        size_t id = vinst_pool.size();
        for(size_t f = 0; f < nf; ++f) {
            vi->field_tag[f] = make_alloca(tag_ty, ("vt_" + std::to_string(id) + "_" + std::to_string(f)).c_str());
            vi->field_val[f] = make_alloca(word, ("vv_" + std::to_string(id) + "_" + std::to_string(f)).c_str());
        }
        VInst *raw = vi.get();
        vinst_pool.push_back(std::move(vi));
        return raw;
    }

    void init_vinst_defaults(VInst *vi) {
        size_t nf = vi->cls->_defaultvalues.size();
        for(size_t f = 0; f < nf; ++f) {
            const SQObjectPtr &dv = vi->cls->_defaultvalues[f].val;
            SQInteger bits = 0;
            std::memcpy(&bits, &dv._unVal, sizeof(bits));
            LLVMBuildStore(b, LLVMConstInt(tag_ty, sq_type(dv), false), vi->field_tag[f]);
            LLVMBuildStore(b, integer(bits), vi->field_val[f]);
        }
    }

    void clear_vinst(FrameState &F, SQInteger r) {
        if(r >= 0 && r < (SQInteger)F.vinst.size()) F.vinst[r] = nullptr;
    }

    void clear_known_inst(FrameState &F, SQInteger r) {
        if(r >= 0 && r < (SQInteger)F.known_inst_cls.size()) {
            F.known_inst_cls[r] = nullptr;
            F.known_inst_ptr[r] = nullptr;
        }
    }

    void set_known_inst(FrameState &F, SQInteger r, SQClass *cls, LLVMValueRef inst_p) {
        if(r >= 0 && r < (SQInteger)F.known_inst_cls.size() && !F.plan.captured[r]) {
            F.known_inst_cls[r] = cls;
            F.known_inst_ptr[r] = inst_p;
        }
    }

    void set_vinst(FrameState &F, SQInteger r, VInst *vi) {
        if(r < 0 || r >= (SQInteger)F.vinst.size()) return;
        clear_known_inst(F, r);
        if(!F.vinst[r] && (F.dirty_boxed[r] || (F.parent == nullptr && r < F.plan.p->_nparameters))) {
            null_slot_fast(raw_slot_ptr(F.slot_offset + r));
        }
        F.vinst[r] = vi;
    }

    LLVMValueRef emit_alloc_and_fill_vinst(VInst *vi) {
        auto inst_p = helper_call((uintptr_t)&gen_alloc_inst, pointer, {ptr_const((uintptr_t)vi->cls)});
        size_t nf = vi->cls->_defaultvalues.size();
        for(size_t f = 0; f < nf; ++f) {
            auto fsp = byte_gep(inst_p, (SQInteger)offsetof(SQInstance, _values) + (SQInteger)f * (SQInteger)sizeof(SQObjectPtr), "vfsp");
            auto ft = LLVMBuildLoad2(b, tag_ty, vi->field_tag[f], "vft");
            auto fv = LLVMBuildLoad2(b, word, vi->field_val[f], "vfv");
            LLVMBuildStore(b, ft, slot_type_ptr(fsp));
            LLVMBuildStore(b, fv, slot_val_ptr(fsp));
        }
        return inst_p;
    }

    bool vinst_has_other_ref(FrameState &F, VInst *vi, SQInteger skip_reg) {
        for(FrameState *cur = &F; cur != nullptr; cur = cur->parent) {
            for(SQInteger r = 0; r < (SQInteger)cur->vinst.size(); ++r) {
                if(cur == &F && r == skip_reg) continue;
                if(cur->vinst[r] == vi) return true;
            }
        }
        return false;
    }

    // Store a dead, unaliased VInst into an instance field slot `fsp`, reusing the existing
    // SQInstance in-place whenever `old_inst->_class == vi->cls && _uiRef == 1 && _weakref == null`!
    bool try_emit_store_vinst_inplace(FrameState &F, SQInteger ip, const SQInstruction &i,
                                      LLVMValueRef fsp, SQInteger val_reg, VInst *vi) {
        bool has_next = (ip + 1 < F.plan.p->_ninstructions);
        if(!vi) return false;
        if(i._arg0 != 255 && has_next && F.plan.analysis.live_in[ip + 1].test(i._arg0)) return false;
        if(has_next && F.plan.analysis.live_in[ip + 1].test(val_reg)) return false;
        if(vinst_has_other_ref(F, vi, val_reg)) return false;

        // Drop any dead dirty_rc temps in F first so stale refs to `old_inst` (e.g. `this.v = this.v + x`)
        // decrement `_uiRef` back to 1 before the uniqueness check!
        for(SQInteger r = 0; r < (SQInteger)F.dirty_rc.size(); ++r) {
            if(r == i._arg1 || r == i._arg2 || r == val_reg) continue;
            if(!F.dirty_rc[r] || F.vinst[r] || F.plan.captured[r] || F.alias_parent_slot[r] >= 0) continue;
            if(F.parent == nullptr && r < F.plan.p->_nparameters) continue;
            if(F.plan.analysis.live_in[ip].test(r) || (has_next && F.plan.analysis.live_in[ip + 1].test(r))) continue;
            null_slot_fast(raw_slot_ptr(F.slot_offset + r));
            F.dirty_rc[r] = false;
            F.dirty_boxed[r] = false;
            clear_known_inst(F, r);
        }

        auto old_t = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(fsp), "rft");
        auto is_inst = LLVMBuildICmp(b, LLVMIntEQ, old_t, LLVMConstInt(tag_ty, OT_INSTANCE, false), "rfii");
        auto chk_bb = LLVMAppendBasicBlockInContext(c, fn, "rf_chk");
        auto reuse_bb = LLVMAppendBasicBlockInContext(c, fn, "rf_use");
        auto alloc_bb = LLVMAppendBasicBlockInContext(c, fn, "rf_alc");
        auto done_bb = LLVMAppendBasicBlockInContext(c, fn, "rf_dn");
        LLVMBuildCondBr(b, is_inst, chk_bb, alloc_bb);

        LLVMPositionBuilderAtEnd(b, chk_bb);
        auto old_p = LLVMBuildLoad2(b, pointer, slot_val_ptr(fsp), "rfo");
        auto old_cls = LLVMBuildLoad2(b, pointer, byte_gep(old_p, (SQInteger)offsetof(SQInstance, _class), "rfcp"), "rfc");
        auto old_ref = LLVMBuildLoad2(b, word, byte_gep(old_p, (SQInteger)offsetof(SQRefCounted, _uiRef), "rfrp"), "rfr");
        auto old_wr = LLVMBuildLoad2(b, pointer, byte_gep(old_p, (SQInteger)offsetof(SQRefCounted, _weakref), "rfwp"), "rfw");
        auto ok_cls = LLVMBuildICmp(b, LLVMIntEQ, old_cls, ptr_const((uintptr_t)vi->cls), "rfoc");
        auto ok_ref = LLVMBuildICmp(b, LLVMIntEQ, old_ref, integer(1), "rfor");
        auto ok_wr = LLVMBuildICmp(b, LLVMIntEQ, old_wr, LLVMConstNull(pointer), "rfow");
        auto can_reuse = LLVMBuildAnd(b, LLVMBuildAnd(b, ok_cls, ok_ref, "rfo1"), ok_wr, "rfok");
        LLVMBuildCondBr(b, can_reuse, reuse_bb, alloc_bb);

        // Fast in-place reuse: overwrite scalar fields directly inside `old_p` (zero malloc/free)!
        LLVMPositionBuilderAtEnd(b, reuse_bb);
        for(size_t f = 0; f < vi->field_tag.size(); ++f) {
            auto ofsp = byte_gep(old_p, (SQInteger)offsetof(SQInstance, _values) + (SQInteger)f * (SQInteger)sizeof(SQObjectPtr), "rfsp");
            null_slot_fast(ofsp);
            auto vt = LLVMBuildLoad2(b, tag_ty, vi->field_tag[f], "rfvt");
            auto vv = LLVMBuildLoad2(b, word, vi->field_val[f], "rfvv");
            LLVMBuildStore(b, vt, slot_type_ptr(ofsp));
            LLVMBuildStore(b, vv, slot_val_ptr(ofsp));
        }
        LLVMBuildBr(b, done_bb);

        // Fallback: allocate fresh SQInstance and replace `fsp`
        LLVMPositionBuilderAtEnd(b, alloc_bb);
        auto new_p = emit_alloc_and_fill_vinst(vi);
        auto nref_p = byte_gep(new_p, (SQInteger)offsetof(SQRefCounted, _uiRef), "rfnrp");
        auto nref_v = LLVMBuildLoad2(b, word, nref_p, "rfnrv");
        LLVMBuildStore(b, LLVMBuildAdd(b, nref_v, integer(1), "rfnr1"), nref_p);
        null_slot_fast(fsp);
        LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_INSTANCE, false), slot_type_ptr(fsp));
        LLVMBuildStore(b, new_p, slot_val_ptr(fsp));
        LLVMBuildBr(b, done_bb);

        LLVMPositionBuilderAtEnd(b, done_bb);
        F.vinst[val_reg] = nullptr;
        return true;
    }

    void materialize_vinst(FrameState &F, VInst *vi) {
        if(!vi) return;
        auto inst_p = emit_alloc_and_fill_vinst(vi);
        SQInteger nrefs = 0;
        for(FrameState *cur = &F; cur != nullptr; cur = cur->parent) {
            for(SQInteger r = 0; r < (SQInteger)cur->vinst.size(); ++r) {
                if(cur->vinst[r] == vi) {
                    auto sp = raw_slot_ptr(cur->slot_offset + r);
                    helper_call((uintptr_t)&gen_store_instance, void_ty, {sp, inst_p});
                    mark_dirty(*cur, r, true);
                    cur->vinst[r] = nullptr;
                    nrefs++;
                }
            }
        }
        if(nrefs == 0) {
            helper_call((uintptr_t)&gen_release_ref, void_ty, {inst_p});
        }
    }

    static bool vinst_slot_live_at_deopt(const FrameState *cur, const FrameState *child, SQInteger leaf_ip, SQInteger r) {
        if(!child) {
            return leaf_ip >= 0 && leaf_ip < (SQInteger)cur->plan.analysis.live_in.size() &&
                   cur->plan.analysis.live_in[leaf_ip].test(r);
        }
        if(child->is_tailcall) return false;
        SQInteger pip = child->call_ip + 1 < cur->plan.p->_ninstructions ? child->call_ip + 1 : child->call_ip;
        if(r == child->call_dst) return false;
        return pip >= 0 && pip < (SQInteger)cur->plan.analysis.live_in.size() &&
               cur->plan.analysis.live_in[pip].test(r);
    }

    bool has_any_live_vinst(const FrameState &F, SQInteger leaf_ip) const {
        const FrameState *child = nullptr;
        for(const FrameState *cur = &F; cur != nullptr; child = cur, cur = cur->parent) {
            for(SQInteger r = 0; r < (SQInteger)cur->vinst.size(); ++r) {
                if(cur->vinst[r] && vinst_slot_live_at_deopt(cur, child, leaf_ip, r)) return true;
            }
        }
        return false;
    }

    // Materialize only LIVE active VInsts along the frame chain into stack slots on a cold deopt path,
    // WITHOUT mutating FrameState::vinst (so normal hot blocks continue with VInsts virtual!).
    void emit_materialize_vinsts_cold(FrameState &F, SQInteger leaf_ip) {
        std::vector<VInst *> uniq;
        const FrameState *child = nullptr;
        for(const FrameState *cur = &F; cur != nullptr; child = cur, cur = cur->parent) {
            for(SQInteger r = 0; r < (SQInteger)cur->vinst.size(); ++r) {
                VInst *vi = cur->vinst[r];
                if(vi && vinst_slot_live_at_deopt(cur, child, leaf_ip, r) &&
                   std::find(uniq.begin(), uniq.end(), vi) == uniq.end()) {
                    uniq.push_back(vi);
                }
            }
        }
        for(VInst *vi : uniq) {
            auto inst_p = emit_alloc_and_fill_vinst(vi);
            child = nullptr;
            for(FrameState *cur = &F; cur != nullptr; child = cur, cur = cur->parent) {
                for(SQInteger r = 0; r < (SQInteger)cur->vinst.size(); ++r) {
                    if(cur->vinst[r] == vi && vinst_slot_live_at_deopt(cur, child, leaf_ip, r)) {
                        auto sp = raw_slot_ptr(cur->slot_offset + r);
                        helper_call((uintptr_t)&gen_store_instance, void_ty, {sp, inst_p});
                    }
                }
            }
        }
    }

    LLVMValueRef integer(SQInteger v) { return LLVMConstInt(word, (unsigned long long)v, true); }
    LLVMValueRef ptr_const(uintptr_t p) { return LLVMConstIntToPtr(integer((SQInteger)p), pointer); }
    LLVMValueRef byte_gep(LLVMValueRef base, SQInteger off, const char *name) {
        auto o = integer(off);
        return LLVMBuildGEP2(b, i8, base, &o, 1, name);
    }
    LLVMValueRef slot_type_ptr(LLVMValueRef sp) { return byte_gep(sp, (SQInteger)offsetof(SQObject, _type), "tp"); }
    LLVMValueRef slot_val_ptr(LLVMValueRef sp)  { return byte_gep(sp, (SQInteger)offsetof(SQObject, _unVal), "vp"); }

    LLVMValueRef helper_call(uintptr_t addr, LLVMTypeRef ret, std::initializer_list<LLVMValueRef> args) {
        std::vector<LLVMTypeRef> tys;
        std::vector<LLVMValueRef> vs(args);
        for(auto v : vs) tys.push_back(LLVMTypeOf(v));
        auto fty = LLVMFunctionType(ret, tys.data(), (unsigned)tys.size(), false);
        return LLVMBuildCall2(b, fty, ptr_const(addr), vs.data(), (unsigned)vs.size(),
                              ret == void_ty ? "" : "h");
    }

    LLVMValueRef make_alloca(LLVMTypeRef ty, const char *name) {
        return LLVMBuildAlloca(ab, ty, name);
    }

    void reload_svals() {
        auto vals_pp = byte_gep(vm_p, (SQInteger)offsetof(SQVM, _stack) + SQObjectPtrVec::RawValuesOffset(), "svpp");
        LLVMBuildStore(b, LLVMBuildLoad2(b, pointer, vals_pp, "svp"), svals_alloca);
    }

    LLVMValueRef stack_slot_ptr(LLVMValueRef idx) {
        auto svals = LLVMBuildLoad2(b, pointer, svals_alloca, "sv");
        auto off = LLVMBuildMul(b, idx, integer((SQInteger)sizeof(SQObjectPtr)), "so");
        return LLVMBuildGEP2(b, i8, svals, &off, 1, "sp");
    }

    LLVMValueRef raw_slot_ptr(SQInteger abs_slot_offset) {
        return stack_slot_ptr(LLVMBuildAdd(b, sbase_v, integer(abs_slot_offset), "si"));
    }

    LLVMValueRef slot_ptr(FrameState &F, SQInteger r) {
        if(r >= 0 && r < (SQInteger)F.vinst.size() && F.vinst[r]) {
            materialize_vinst(F, F.vinst[r]);
        }
        if(r >= 0 && r < (SQInteger)F.alias_parent_slot.size() && F.alias_parent_slot[r] >= 0 && F.parent) {
            return slot_ptr(*F.parent, F.alias_parent_slot[r]);
        }
        return raw_slot_ptr(F.slot_offset + r);
    }

    LLVMValueRef frame_base_ptr(const FrameState &F) {
        return raw_slot_ptr(F.slot_offset);
    }

    LLVMValueRef frame_sbase_i64(const FrameState &F) {
        return F.slot_offset == 0 ? sbase_v : LLVMBuildAdd(b, sbase_v, integer(F.slot_offset), "fsb");
    }

    void mark_dirty(FrameState &F, SQInteger r, bool may_be_rc = true) {
        clear_vinst(F, r);
        clear_known_inst(F, r);
        if(r >= 0 && r < (SQInteger)F.dirty_boxed.size()) {
            if(F.parent == nullptr && r < F.plan.p->_nparameters) return;
            if(F.alias_parent_slot[r] >= 0) return;
            F.dirty_boxed[r] = true;
            if(may_be_rc && r < (SQInteger)F.dirty_rc.size()) F.dirty_rc[r] = true;
        }
    }

    // Inline fast refcount-exact slot copy (zero C++ calls when old->_uiRef > 1)!
    void copy_slot_fast(LLVMValueRef dst_sp, LLVMValueRef src_sp) {
        auto st = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(src_sp), "st");
        auto sv = LLVMBuildLoad2(b, word, slot_val_ptr(src_sp), "sv");
        // 1. AddRef src if refcounted (BEFORE Release dst to handle self-copy!).
        auto src_rc = LLVMBuildICmp(b, LLVMIntNE,
            LLVMBuildAnd(b, st, LLVMConstInt(tag_ty, SQOBJECT_REF_COUNTED, false), "srcm"),
            LLVMConstInt(tag_ty, 0, false), "issrc");
        auto inc_bb = LLVMAppendBasicBlockInContext(c, fn, "rci");
        auto aft_inc = LLVMAppendBasicBlockInContext(c, fn, "rcia");
        LLVMBuildCondBr(b, src_rc, inc_bb, aft_inc);
        LLVMPositionBuilderAtEnd(b, inc_bb);
        auto src_obj = LLVMBuildIntToPtr(b, sv, pointer, "sobj");
        auto src_ref_p = byte_gep(src_obj, (SQInteger)offsetof(SQRefCounted, _uiRef), "srp");
        auto cur_sr = LLVMBuildLoad2(b, word, src_ref_p, "sr");
        LLVMBuildStore(b, LLVMBuildAdd(b, cur_sr, integer(1), "sr1"), src_ref_p);
        LLVMBuildBr(b, aft_inc);

        LLVMPositionBuilderAtEnd(b, aft_inc);
        auto dt = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(dst_sp), "dt");
        auto dv = LLVMBuildLoad2(b, word, slot_val_ptr(dst_sp), "dv");
        LLVMBuildStore(b, st, slot_type_ptr(dst_sp));
        LLVMBuildStore(b, sv, slot_val_ptr(dst_sp));

        // 2. Release old dst if refcounted.
        auto dst_rc = LLVMBuildICmp(b, LLVMIntNE,
            LLVMBuildAnd(b, dt, LLVMConstInt(tag_ty, SQOBJECT_REF_COUNTED, false), "dstm"),
            LLVMConstInt(tag_ty, 0, false), "isdst");
        auto dec_bb = LLVMAppendBasicBlockInContext(c, fn, "rcd");
        auto rel_bb = LLVMAppendBasicBlockInContext(c, fn, "rcr");
        auto done_bb = LLVMAppendBasicBlockInContext(c, fn, "rcx");
        LLVMBuildCondBr(b, dst_rc, dec_bb, done_bb);
        LLVMPositionBuilderAtEnd(b, dec_bb);
        auto dst_obj = LLVMBuildIntToPtr(b, dv, pointer, "dobj");
        auto dst_ref_p = byte_gep(dst_obj, (SQInteger)offsetof(SQRefCounted, _uiRef), "drp");
        auto new_dr = LLVMBuildSub(b, LLVMBuildLoad2(b, word, dst_ref_p, "dr"), integer(1), "dr1");
        LLVMBuildStore(b, new_dr, dst_ref_p);
        LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, new_dr, integer(0), "dr0"), rel_bb, done_bb);
        LLVMPositionBuilderAtEnd(b, rel_bb);
        helper_call((uintptr_t)&gen_release_ref, void_ty, {dst_obj});
        LLVMBuildBr(b, done_bb);
        LLVMPositionBuilderAtEnd(b, done_bb);
    }

    // Inline fast scalar store into boxed slot (releases old refcounted value inline!).
    void store_scalar_slot_fast(LLVMValueRef sp, SQObjectType ot, LLVMValueRef val_i64) {
        auto dt = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(sp), "dt");
        auto dv = LLVMBuildLoad2(b, word, slot_val_ptr(sp), "dv");
        LLVMBuildStore(b, LLVMConstInt(tag_ty, ot, false), slot_type_ptr(sp));
        LLVMBuildStore(b, val_i64, slot_val_ptr(sp));
        auto dst_rc = LLVMBuildICmp(b, LLVMIntNE,
            LLVMBuildAnd(b, dt, LLVMConstInt(tag_ty, SQOBJECT_REF_COUNTED, false), "dstm"),
            LLVMConstInt(tag_ty, 0, false), "isdst");
        auto dec_bb = LLVMAppendBasicBlockInContext(c, fn, "srd");
        auto rel_bb = LLVMAppendBasicBlockInContext(c, fn, "srr");
        auto done_bb = LLVMAppendBasicBlockInContext(c, fn, "srx");
        LLVMBuildCondBr(b, dst_rc, dec_bb, done_bb);
        LLVMPositionBuilderAtEnd(b, dec_bb);
        auto dst_obj = LLVMBuildIntToPtr(b, dv, pointer, "dobj");
        auto dst_ref_p = byte_gep(dst_obj, (SQInteger)offsetof(SQRefCounted, _uiRef), "drp");
        auto new_dr = LLVMBuildSub(b, LLVMBuildLoad2(b, word, dst_ref_p, "dr"), integer(1), "dr1");
        LLVMBuildStore(b, new_dr, dst_ref_p);
        LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, new_dr, integer(0), "dr0"), rel_bb, done_bb);
        LLVMPositionBuilderAtEnd(b, rel_bb);
        helper_call((uintptr_t)&gen_release_ref, void_ty, {dst_obj});
        LLVMBuildBr(b, done_bb);
        LLVMPositionBuilderAtEnd(b, done_bb);
    }

    void store_scalar_slot_raw(LLVMValueRef sp, SQObjectType ot, LLVMValueRef val_i64) {
        LLVMBuildStore(b, LLVMConstInt(tag_ty, ot, false), slot_type_ptr(sp));
        LLVMBuildStore(b, val_i64, slot_val_ptr(sp));
    }

    void null_slot_fast(LLVMValueRef sp) {
        store_scalar_slot_fast(sp, OT_NULL, integer(0));
    }

    void check_err(LLVMValueRef ok_i64) {
        auto next = LLVMAppendBasicBlockInContext(c, fn, "ok");
        LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntNE, ok_i64, integer(0), "is_ok"), next, err_bb);
        LLVMPositionBuilderAtEnd(b, next);
    }

    void materialize_slot(FrameState &F, SQInteger r, FlowType ft) {
        if(r >= 0 && r < (SQInteger)F.vinst.size() && F.vinst[r]) {
            materialize_vinst(F, F.vinst[r]);
            return;
        }
        if(!is_unboxed(ft) || !F.uval[r]) return;
        mark_dirty(F, r, true);
        store_scalar_slot_fast(slot_ptr(F, r), sq_type_of_ft(ft), LLVMBuildLoad2(b, word, F.uval[r], "uv"));
    }

    void materialize_live_at(FrameState &F, SQInteger at_ip, const std::vector<FlowType> &fts, SQInteger skip_reg = -1) {
        const SQSlotSet &live = F.plan.analysis.live_in[at_ip];
        for(SQInteger r = 0; r < F.plan.p->_stacksize; ++r) {
            if(r == skip_reg || !live.test(r)) continue;
            if(is_unboxed(fts[r]) && F.uval[r]) {
                store_scalar_slot_fast(raw_slot_ptr(F.slot_offset + r), sq_type_of_ft(fts[r]),
                                       LLVMBuildLoad2(b, word, F.uval[r], "duv"));
            }
        }
    }

    void cleanup_dirty_boxed(FrameState &F) {
        bool has_captured = false;
        for(SQInteger r = 0; r < F.plan.p->_stacksize; ++r) {
            if(F.plan.captured[r]) { has_captured = true; break; }
        }
        if(has_captured) {
            helper_call((uintptr_t)&gen_close_outers, void_ty, {vm_p, frame_sbase_i64(F), integer(0)});
        }
        for(SQInteger r = 0; r < F.plan.p->_stacksize; ++r) {
            if(F.dirty_boxed[r]) {
                null_slot_fast(raw_slot_ptr(F.slot_offset + r));
            }
        }
    }

    LLVMBasicBlockRef get_deopt(FrameState &F, SQInteger ip) {
        if(!F.deopt_bbs[ip]) {
            F.deopt_bbs[ip] = LLVMAppendBasicBlockInContext(c, fn, ("deopt_" + std::to_string(ip)).c_str());
        }
        return F.deopt_bbs[ip];
    }

    LLVMBasicBlockRef get_deopt_site(FrameState &F, SQInteger ip) {
        if(ip >= 0 && ip < (SQInteger)F.plan.deopt_redirect.size() && F.plan.deopt_redirect[ip] >= 0) {
            ip = F.plan.deopt_redirect[ip];
        }
        LLVMBasicBlockRef target = get_deopt(F, ip);
        if(!has_any_live_vinst(F, ip)) return target;
        LLVMBasicBlockRef cur_bb = LLVMGetInsertBlock(b);
        LLVMBasicBlockRef vbb = LLVMAppendBasicBlockInContext(c, fn, ("vdeopt_" + std::to_string(ip)).c_str());
        LLVMPositionBuilderAtEnd(b, vbb);
        emit_materialize_vinsts_cold(F, ip);
        LLVMBuildBr(b, target);
        LLVMPositionBuilderAtEnd(b, cur_bb);
        return vbb;
    }

    void guard_deopt(FrameState &F, LLVMValueRef cond, SQInteger ip) {
        auto next = LLVMAppendBasicBlockInContext(c, fn, "ok");
        LLVMBuildCondBr(b, cond, next, get_deopt_site(F, ip));
        LLVMPositionBuilderAtEnd(b, next);
    }

    // Squirrel calls in a coroutine must leave a resumable caller. An
    // out-of-line JIT call adds native depth and may enter a second Execute
    // activation. Let the VM push the callee instead. The callee can still
    // enter native code from its own frame and suspend there.
    void guard_script_call(FrameState &F, SQInteger ip, SQFunctionProto *target) {
        if(!sqjit_llvm_may_suspend(target)) return;
        auto root = ptr_const((uintptr_t)_thread(ss->_root_vm));
        guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, vm_p, root, "rootvm"), ip);
    }

    void guard_dynamic_call(FrameState &F, SQInteger ip, LLVMValueRef callee, LLVMValueRef tag) {
        auto check = LLVMAppendBasicBlockInContext(c, fn, "coroutine_call");
        auto proceed = LLVMAppendBasicBlockInContext(c, fn, "dispatch");
        auto script = LLVMBuildOr(b,
            LLVMBuildICmp(b, LLVMIntEQ, tag, LLVMConstInt(tag_ty, OT_CLOSURE, false), "closure"),
            LLVMBuildICmp(b, LLVMIntEQ, tag, LLVMConstInt(tag_ty, OT_CLASS, false), "class"), "script");
        auto root = ptr_const((uintptr_t)_thread(ss->_root_vm));
        auto child = LLVMBuildICmp(b, LLVMIntNE, vm_p, root, "childvm");
        LLVMBuildCondBr(b, LLVMBuildAnd(b, script, child, "check_call"), check, proceed);
        LLVMPositionBuilderAtEnd(b, check);
        auto needs_vm = helper_call((uintptr_t)&gen_needs_vm_call, word, {callee});
        LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntNE, needs_vm, integer(0), "may_suspend"),
                        get_deopt_site(F, ip), proceed);
        LLVMPositionBuilderAtEnd(b, proceed);
    }

    // Emit cold deoptimization sequence (handles both depth 0 AND nested inlined frames!).
    void emit_deopt_sequence(FrameState &F, SQInteger resume_ip, bool is_post_helper, SQInteger skip_reg) {
        const auto &fts = is_post_helper ? F.plan.out_ft[resume_ip > 0 ? resume_ip - 1 : 0] : F.plan.in_ft[resume_ip];
        if(F.parent == nullptr) {
            // Root frame deopt: materialize live unboxed regs and return SQ_JIT_NATIVE_SIDE_EXIT with resume_ip!
            materialize_live_at(F, resume_ip, fts, skip_reg);
            helper_call((uintptr_t)&gen_assign_scalar, void_ty, {out_p, integer(OT_INTEGER), integer(resume_ip)});
            LLVMBuildRet(b, integer(SQ_JIT_NATIVE_SIDE_EXIT));
            return;
        }
        // Nested inlined frame deopt: collect chain outer-to-inner [F0, F1, ..., F]!
        std::vector<FrameState *> chain;
        for(FrameState *cur = &F; cur != nullptr; cur = cur->parent) chain.push_back(cur);
        std::reverse(chain.begin(), chain.end());

        // 1. Root frame F0: materialize live regs at F1->call_ip + 1 (skipping F1->call_dst), sync ci->_ip.
        FrameState *F0 = chain[0];
        FrameState *F1 = chain[1];
        if(!F1->is_tailcall) {
            SQInteger r0_ip = F1->call_ip + 1 < F0->plan.p->_ninstructions ? F1->call_ip + 1 : F1->call_ip;
            materialize_live_at(*F0, r0_ip, F0->plan.out_ft[F1->call_ip], F1->call_dst);
            auto ci_p = LLVMBuildLoad2(b, pointer, byte_gep(vm_p, (SQInteger)offsetof(SQVM, ci), "cip"), "ci");
            LLVMBuildStore(b, ptr_const((uintptr_t)&F0->plan.p->_instructions[r0_ip]),
                           byte_gep(ci_p, (SQInteger)offsetof(SQVM::CallInfo, _ip), "ipp"));
        }

        // 2. Push/tail-replace each inlined frame F1..Fd outer-to-inner!
        SQInteger active_sbase_off = 0; // tracks current top frame's slot offset for tailcall
        for(size_t k = 1; k < chain.size(); ++k) {
            FrameState *Fk = chain[k];
            bool is_leaf = (k + 1 == chain.size());
            SQInteger fk_ip = is_leaf ? resume_ip : (chain[k + 1]->call_ip + 1 < Fk->plan.p->_ninstructions ? chain[k + 1]->call_ip + 1 : chain[k + 1]->call_ip);
            SQInteger fk_skip = is_leaf ? skip_reg : chain[k + 1]->call_dst;
            const auto &fk_fts = is_leaf ? fts : Fk->plan.out_ft[chain[k + 1]->call_ip];

            // Copy any aliased read-only params into Fk's actual slot range before pushing/tailing.
            for(SQInteger a = 0; a < Fk->plan.p->_nparameters; ++a) {
                if(Fk->alias_parent_slot[a] >= 0) {
                    copy_slot_fast(raw_slot_ptr(Fk->slot_offset + a), slot_ptr(*Fk->parent, Fk->alias_parent_slot[a]));
                }
            }
            // Materialize Fk's live unboxed regs into Fk->slot_offset + r.
            materialize_live_at(*Fk, fk_ip, fk_fts, fk_skip);

            if(Fk->is_tailcall) {
                helper_call((uintptr_t)&gen_deopt_inline_tail, void_ty,
                            {vm_p, LLVMBuildAdd(b, sbase_v, integer(active_sbase_off), "psb"),
                             frame_sbase_i64(*Fk), Fk->clo_v, integer(fk_ip)});
            } else {
                helper_call((uintptr_t)&gen_deopt_inline_push, void_ty,
                            {vm_p, frame_sbase_i64(*Fk), Fk->clo_v, integer(Fk->call_dst), integer(fk_ip)});
                active_sbase_off = Fk->slot_offset;
            }
            reload_svals();
        }
        helper_call((uintptr_t)&gen_assign_scalar, void_ty, {out_p, integer(OT_INTEGER), integer(-2)});
        LLVMBuildRet(b, integer(SQ_JIT_NATIVE_SIDE_EXIT));
    }

    void guard_post_unbox(FrameState &F, LLVMValueRef ok_t, SQInteger ip, SQInteger dst_reg) {
        SQInteger next_ip = ip + 1 < F.plan.p->_ninstructions ? ip + 1 : ip;
        auto ok_bb = LLVMAppendBasicBlockInContext(c, fn, "puok");
        auto bad_bb = LLVMAppendBasicBlockInContext(c, fn, "pubad");
        LLVMBuildCondBr(b, ok_t, ok_bb, bad_bb);
        LLVMPositionBuilderAtEnd(b, bad_bb);
        emit_materialize_vinsts_cold(F, next_ip);
        emit_deopt_sequence(F, next_ip, true, dst_reg);
        LLVMPositionBuilderAtEnd(b, ok_bb);
    }

    void emit_epoch_check(FrameState &F, SQInteger at_ip, bool require = false) {
        if(require) global_needs_epoch = true;
        if(!global_needs_epoch || !epoch_dirty) return;
        auto ep_p = ptr_const((uintptr_t)&ss->_jit_class_epoch);
        auto cur_ep = LLVMBuildLoad2(b, word, ep_p, "ep");
        guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, cur_ep, integer((SQInteger)compiled_epoch), "epok"), at_ip);
        epoch_dirty = false;
    }

    // Reconcile unboxed -> boxed transitions, virtual instances, and known-instance cache on CFG edge!
    void emit_edge_br(FrameState &F, const std::vector<FlowType> &edge_out, SQInteger succ,
                      const std::vector<LLVMBasicBlockRef> &blocks) {
        const auto &succ_in = F.plan.in_ft[succ];
        const SQSlotSet &live = F.plan.analysis.live_in[succ];
        bool is_join = F.plan.pred_count[succ] > 1;
        if(is_join && epoch_dirty && global_needs_epoch) {
            emit_epoch_check(F, succ);
        }
        for(SQInteger r = 0; r < F.plan.p->_stacksize; ++r) {
            VInst *jvi = (is_join && succ >= 0 && succ < (SQInteger)F.join_vinst.size() &&
                          r < (SQInteger)F.join_vinst[succ].size()) ? F.join_vinst[succ][r] : nullptr;
            if(jvi && live.test(r)) {
                if(r < (SQInteger)F.vinst.size() && F.vinst[r] && F.vinst[r]->cls == jvi->cls) {
                    VInst *svi = F.vinst[r];
                    for(size_t f = 0; f < jvi->field_tag.size(); ++f) {
                        LLVMBuildStore(b, LLVMBuildLoad2(b, tag_ty, svi->field_tag[f], "jft"), jvi->field_tag[f]);
                        LLVMBuildStore(b, LLVMBuildLoad2(b, word, svi->field_val[f], "jfv"), jvi->field_val[f]);
                    }
                    F.vinst[r] = nullptr;
                } else {
                    if(r < (SQInteger)F.vinst.size() && F.vinst[r]) {
                        materialize_vinst(F, F.vinst[r]);
                    }
                    auto rsp = slot_ptr(F, r);
                    guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(rsp), "jrt"),
                                                 LLVMConstInt(tag_ty, OT_INSTANCE, false), "jri"), succ);
                    auto inst_p = LLVMBuildLoad2(b, pointer, slot_val_ptr(rsp), "jinst");
                    auto cls_p = LLVMBuildLoad2(b, pointer, byte_gep(inst_p, (SQInteger)offsetof(SQInstance, _class), "jcp"), "jcls");
                    guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, cls_p, ptr_const((uintptr_t)jvi->cls), "jcm"), succ);
                    for(size_t f = 0; f < jvi->field_tag.size(); ++f) {
                        auto fsp = byte_gep(inst_p, (SQInteger)offsetof(SQInstance, _values) + (SQInteger)f * (SQInteger)sizeof(SQObjectPtr), "jfsp");
                        auto ft = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(fsp), "jft");
                        auto is_rc = LLVMBuildICmp(b, LLVMIntNE, LLVMBuildAnd(b, ft, LLVMConstInt(tag_ty, SQOBJECT_REF_COUNTED, false), "jrc"),
                                                   LLVMConstInt(tag_ty, 0, false), "jirc");
                        guard_deopt(F, LLVMBuildNot(b, is_rc, "jnrc"), succ);
                        LLVMBuildStore(b, ft, jvi->field_tag[f]);
                        LLVMBuildStore(b, LLVMBuildLoad2(b, word, slot_val_ptr(fsp), "jfv"), jvi->field_val[f]);
                    }
                    if(F.parent != nullptr || r >= F.plan.p->_nparameters) {
                        null_slot_fast(rsp);
                    }
                }
                continue;
            }
            if(is_join && r < (SQInteger)F.vinst.size() && F.vinst[r]) {
                if(live.test(r)) materialize_vinst(F, F.vinst[r]);
                else F.vinst[r] = nullptr;
            }
            if(live.test(r) && is_unboxed(edge_out[r]) && succ_in[r] == FT_BOXED) {
                materialize_slot(F, r, edge_out[r]);
            }
        }
        if(!is_join && succ >= 0 && succ < (SQInteger)F.block_in_vinst.size()) {
            F.block_in_vinst[succ] = F.vinst;
            F.block_in_kcls[succ] = F.known_inst_cls;
            F.block_in_kptr[succ] = F.known_inst_ptr;
            F.block_in_ep_dirty[succ] = epoch_dirty;
        }
        LLVMBuildBr(b, blocks[succ]);
    }

    void emit_cond_edge_br(FrameState &F, LLVMValueRef cond, const std::vector<FlowType> &edge_out,
                           SQInteger true_succ, SQInteger false_succ,
                           const std::vector<LLVMBasicBlockRef> &blocks) {
        auto needs_recon = [&](SQInteger succ) -> bool {
            const auto &succ_in = F.plan.in_ft[succ];
            const SQSlotSet &live = F.plan.analysis.live_in[succ];
            bool is_join = F.plan.pred_count[succ] > 1;
            if(is_join && epoch_dirty && global_needs_epoch) return true;
            for(SQInteger r = 0; r < F.plan.p->_stacksize; ++r) {
                if(is_join && live.test(r) && succ >= 0 && succ < (SQInteger)F.join_vinst.size() &&
                   r < (SQInteger)F.join_vinst[succ].size() && F.join_vinst[succ][r]) return true;
                if(is_join && live.test(r) && r < (SQInteger)F.vinst.size() && F.vinst[r]) return true;
                if(live.test(r) && is_unboxed(edge_out[r]) && succ_in[r] == FT_BOXED) return true;
            }
            return false;
        };
        bool rt = needs_recon(true_succ), rf = needs_recon(false_succ);
        if(!rt && !rf) {
            if(F.plan.pred_count[true_succ] <= 1 && true_succ < (SQInteger)F.block_in_vinst.size()) {
                F.block_in_vinst[true_succ] = F.vinst;
                F.block_in_kcls[true_succ] = F.known_inst_cls;
                F.block_in_kptr[true_succ] = F.known_inst_ptr;
                F.block_in_ep_dirty[true_succ] = epoch_dirty;
            }
            if(F.plan.pred_count[false_succ] <= 1 && false_succ < (SQInteger)F.block_in_vinst.size()) {
                F.block_in_vinst[false_succ] = F.vinst;
                F.block_in_kcls[false_succ] = F.known_inst_cls;
                F.block_in_kptr[false_succ] = F.known_inst_ptr;
                F.block_in_ep_dirty[false_succ] = epoch_dirty;
            }
            LLVMBuildCondBr(b, cond, blocks[true_succ], blocks[false_succ]);
            return;
        }
        auto tbb = rt ? LLVMAppendBasicBlockInContext(c, fn, "er_t") : blocks[true_succ];
        auto fbb = rf ? LLVMAppendBasicBlockInContext(c, fn, "er_f") : blocks[false_succ];
        LLVMBuildCondBr(b, cond, tbb, fbb);
        std::vector<VInst *> saved_vinst = F.vinst;
        std::vector<SQClass *> saved_kcls = F.known_inst_cls;
        std::vector<LLVMValueRef> saved_kptr = F.known_inst_ptr;
        bool saved_ep = epoch_dirty;
        if(rt) {
            LLVMPositionBuilderAtEnd(b, tbb);
            emit_edge_br(F, edge_out, true_succ, blocks);
        } else if(F.plan.pred_count[true_succ] <= 1 && true_succ < (SQInteger)F.block_in_vinst.size()) {
            F.block_in_vinst[true_succ] = saved_vinst;
            F.block_in_kcls[true_succ] = saved_kcls;
            F.block_in_kptr[true_succ] = saved_kptr;
            F.block_in_ep_dirty[true_succ] = saved_ep;
        }
        if(rf) {
            F.vinst = saved_vinst;
            F.known_inst_cls = saved_kcls;
            F.known_inst_ptr = saved_kptr;
            epoch_dirty = saved_ep;
            LLVMPositionBuilderAtEnd(b, fbb);
            emit_edge_br(F, edge_out, false_succ, blocks);
        } else if(F.plan.pred_count[false_succ] <= 1 && false_succ < (SQInteger)F.block_in_vinst.size()) {
            F.block_in_vinst[false_succ] = saved_vinst;
            F.block_in_kcls[false_succ] = saved_kcls;
            F.block_in_kptr[false_succ] = saved_kptr;
            F.block_in_ep_dirty[false_succ] = saved_ep;
        }
    }

    // Inline fast JIT-to-JIT direct call (bypasses SQVM::Execute and LeaveFrame on fast path!).
    // Assumes args are ALREADY in stack[newbase..newbase+nargs-1].
    // Writes result into call_res_alloca; checks error -> err_bb; reloads svals.
    void emit_fast_direct_call(FrameState &F, SQInteger ip, LLVMValueRef clo_ptr,
                               LLVMValueRef newbase, SQInteger nargs, bool known_valid_sig,
                               SQFunctionProto *known_fp = nullptr,
                               LLVMValueRef release_on_err = nullptr,
                               SQInteger call_dst = -1) {
        // Sync caller ci->_ip before calling callee.
        auto ci_p = LLVMBuildLoad2(b, pointer, byte_gep(vm_p, (SQInteger)offsetof(SQVM, ci), "cip"), "ci");
        LLVMBuildStore(b, ptr_const((uintptr_t)&F.plan.p->_instructions[ip + 1]),
                       byte_gep(ci_p, (SQInteger)offsetof(SQVM::CallInfo, _ip), "ipp"));

        auto slow_bb = LLVMAppendBasicBlockInContext(c, fn, "dcs");
        auto fast_bb = LLVMAppendBasicBlockInContext(c, fn, "dcf");
        auto done_bb = LLVMAppendBasicBlockInContext(c, fn, "dcd");

        auto fp_p = known_fp ? ptr_const((uintptr_t)known_fp)
                             : LLVMBuildLoad2(b, pointer, byte_gep(clo_ptr, (SQInteger)offsetof(SQClosure, _function), "fpp"), "fp");
        auto dbg = LLVMBuildLoad2(b, i8, byte_gep(vm_p, (SQInteger)offsetof(SQVM, _debughook), "dbgp"), "dbg");
        auto ok = LLVMBuildICmp(b, LLVMIntEQ, dbg, LLVMConstInt(i8, 0, false), "nodbg");
        auto cstats = LLVMBuildLoad2(b, i8, ptr_const((uintptr_t)&sqjit_context(ss).collect_stats), "cst");
        ok = LLVMBuildAnd(b, ok, LLVMBuildICmp(b, LLVMIntEQ, cstats, LLVMConstInt(i8, 0, false), "nost"), "ok0");

        if(!known_valid_sig) {
            auto env = LLVMBuildLoad2(b, pointer, byte_gep(clo_ptr, (SQInteger)offsetof(SQClosure, _env), "envp"), "env");
            ok = LLVMBuildAnd(b, ok, LLVMBuildICmp(b, LLVMIntEQ, env, LLVMConstNull(pointer), "noenv"), "ok1");
            auto vp = LLVMBuildLoad2(b, word, byte_gep(fp_p, (SQInteger)offsetof(SQFunctionProto, _varparams), "vpp"), "vp");
            ok = LLVMBuildAnd(b, ok, LLVMBuildICmp(b, LLVMIntEQ, vp, integer(0), "novp"), "ok2");
            auto np = LLVMBuildLoad2(b, word, byte_gep(fp_p, (SQInteger)offsetof(SQFunctionProto, _nparameters), "npp"), "np");
            ok = LLVMBuildAnd(b, ok, LLVMBuildICmp(b, LLVMIntEQ, np, integer(nargs), "npok"), "ok3");
        }

        auto jit_p = LLVMBuildLoad2(b, pointer, byte_gep(fp_p, (SQInteger)offsetof(SQFunctionProto, _jit), "jitp"), "jit");
        auto has_jit = LLVMBuildICmp(b, LLVMIntNE, jit_p, LLVMConstNull(pointer), "hjit");
        auto chk2_bb = LLVMAppendBasicBlockInContext(c, fn, "dc2");
        LLVMBuildCondBr(b, LLVMBuildAnd(b, ok, has_jit, "okj"), chk2_bb, slow_bb);

        LLVMPositionBuilderAtEnd(b, chk2_bb);
        auto nat_p = LLVMBuildLoad2(b, pointer, byte_gep(jit_p, (SQInteger)offsetof(SQJitProto, _entry), "natp"), "nat");
        auto has_nat = LLVMBuildICmp(b, LLVMIntNE, nat_p, LLVMConstNull(pointer), "hnat");
        auto chk3_bb = LLVMAppendBasicBlockInContext(c, fn, "dc3");
        LLVMBuildCondBr(b, has_nat, chk3_bb, slow_bb);

        LLVMPositionBuilderAtEnd(b, chk3_bb);
        auto dfn_p = LLVMBuildLoad2(b, pointer, byte_gep(nat_p, (SQInteger)offsetof(SQJitNative, _direct_entry), "dfnp"), "dfn");
        auto has_dfn = LLVMBuildICmp(b, LLVMIntNE, dfn_p, LLVMConstNull(pointer), "hdfn");
        auto css_p = byte_gep(vm_p, (SQInteger)offsetof(SQVM, _callsstacksize), "cssp");
        auto css = LLVMBuildLoad2(b, word, css_p, "css");
        auto acss = LLVMBuildLoad2(b, word, byte_gep(vm_p, (SQInteger)offsetof(SQVM, _alloccallsstacksize), "acssp"), "acss");
        auto fss = known_fp ? integer(known_fp->_stacksize)
                            : LLVMBuildLoad2(b, word, byte_gep(fp_p, (SQInteger)offsetof(SQFunctionProto, _stacksize), "fssp"), "fss");
        auto newtop = LLVMBuildAdd(b, newbase, fss, "ntop");
        auto stk_sz = LLVMBuildLoad2(b, word, byte_gep(vm_p, (SQInteger)offsetof(SQVM, _stack) + SQObjectPtrVec::RawSizeOffset(), "sszp"), "ssz");
        auto nnat_p = byte_gep(vm_p, (SQInteger)offsetof(SQVM, _nnativecalls), "nnatp");
        auto nnat = LLVMBuildLoad2(b, word, nnat_p, "nnat");

        auto fit = LLVMBuildAnd(b, has_dfn, LLVMBuildICmp(b, LLVMIntSLT, css, acss, "csf"), "f1");
        fit = LLVMBuildAnd(b, fit, LLVMBuildICmp(b, LLVMIntSLE, LLVMBuildAdd(b, newtop, integer(MIN_STACK_OVERHEAD), "ntm"), stk_sz, "stf"), "f2");
        fit = LLVMBuildAnd(b, fit, LLVMBuildICmp(b, LLVMIntSLT, nnat, integer(MAX_NATIVE_CALLS - 1), "nnf"), "f3");
        LLVMBuildCondBr(b, fit, fast_bb, slow_bb);

        // FAST INLINE CALL PATH!
        LLVMPositionBuilderAtEnd(b, fast_bb);
        auto sb_p = byte_gep(vm_p, (SQInteger)offsetof(SQVM, _stackbase), "sbp");
        auto top_p = byte_gep(vm_p, (SQInteger)offsetof(SQVM, _top), "topp");
        auto ci_vp = byte_gep(vm_p, (SQInteger)offsetof(SQVM, ci), "civp");
        auto prev_sb = LLVMBuildLoad2(b, word, sb_p, "psb");
        auto prev_top = LLVMBuildLoad2(b, word, top_p, "ptop");

        auto cstk = LLVMBuildLoad2(b, pointer, byte_gep(vm_p, (SQInteger)offsetof(SQVM, _callsstack), "cstkp"), "cstk");
        auto ci_off = LLVMBuildMul(b, css, integer((SQInteger)sizeof(SQVM::CallInfo)), "cio");
        auto nci = LLVMBuildGEP2(b, i8, cstk, &ci_off, 1, "nci");

        auto d_sb = LLVMBuildTrunc(b, LLVMBuildSub(b, newbase, prev_sb, "dsb"), i32, "dsb32");
        auto d_top = LLVMBuildTrunc(b, LLVMBuildSub(b, prev_top, prev_sb, "dtop"), i32, "dtop32");
        LLVMBuildStore(b, d_sb, byte_gep(nci, (SQInteger)offsetof(SQVM::CallInfo, _prevstkbase), "psbp"));
        LLVMBuildStore(b, d_top, byte_gep(nci, (SQInteger)offsetof(SQVM::CallInfo, _prevtop), "ptopp"));
        LLVMBuildStore(b, LLVMConstInt(i32, 0, false), byte_gep(nci, (SQInteger)offsetof(SQVM::CallInfo, _etraps), "etp"));
        LLVMBuildStore(b, LLVMConstInt(i32, 1, false), byte_gep(nci, (SQInteger)offsetof(SQVM::CallInfo, _ncalls), "ncp"));
        LLVMBuildStore(b, LLVMConstNull(pointer), byte_gep(nci, (SQInteger)offsetof(SQVM::CallInfo, _generator), "gp"));
        LLVMBuildStore(b, integer(0), byte_gep(nci, (SQInteger)offsetof(SQVM::CallInfo, _root), "rp"));
        LLVMBuildStore(b, LLVMConstInt(i32, (SQInt32)call_dst, true), byte_gep(nci, (SQInteger)offsetof(SQVM::CallInfo, _target), "tgp"));
        auto lits = known_fp ? ptr_const((uintptr_t)known_fp->_literals)
                             : LLVMBuildLoad2(b, pointer, byte_gep(fp_p, (SQInteger)offsetof(SQFunctionProto, _literals), "litsp"), "lits");
        auto insns = known_fp ? ptr_const((uintptr_t)known_fp->_instructions)
                              : LLVMBuildLoad2(b, pointer, byte_gep(fp_p, (SQInteger)offsetof(SQFunctionProto, _instructions), "insp"), "ins");
        LLVMBuildStore(b, lits, byte_gep(nci, (SQInteger)offsetof(SQVM::CallInfo, _literals), "clitp"));
        LLVMBuildStore(b, insns, byte_gep(nci, (SQInteger)offsetof(SQVM::CallInfo, _ip), "cipp"));
        // Own a reference on nci->_closure so tail-call deopt / LeaveFrame can never drop clo_ptr to 0 prematurely!
        auto nci_clo = byte_gep(nci, (SQInteger)offsetof(SQVM::CallInfo, _closure), "cclop");
        auto clo_rp = byte_gep(clo_ptr, (SQInteger)offsetof(SQRefCounted, _uiRef), "clorp");
        LLVMBuildStore(b, LLVMBuildAdd(b, LLVMBuildLoad2(b, word, clo_rp, "clor"), integer(1), "clor1"), clo_rp);
        LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_CLOSURE, false), slot_type_ptr(nci_clo));
        LLVMBuildStore(b, LLVMBuildPtrToInt(b, clo_ptr, word, "cloi"), slot_val_ptr(nci_clo));

        LLVMBuildStore(b, LLVMBuildAdd(b, css, integer(1), "css1"), css_p);
        LLVMBuildStore(b, nci, ci_vp);
        LLVMBuildStore(b, newbase, sb_p);
        auto regs_p = byte_gep(vm_p, SQVM::RawRegistersOffset(), "regsp");
        LLVMBuildStore(b, stack_slot_ptr(newbase), regs_p);
        LLVMBuildStore(b, newtop, top_p);
        LLVMBuildStore(b, LLVMBuildAdd(b, nnat, integer(1), "nn1"), nnat_p);

        LLVMTypeRef dargs[] = {pointer, pointer, word, pointer};
        auto dfty = LLVMFunctionType(word, dargs, 4, false);
        LLVMValueRef dv[] = {vm_p, clo_ptr, newbase, call_res_alloca};
        auto st = LLVMBuildCall2(b, dfty, dfn_p, dv, 4, "dst");

        LLVMBuildStore(b, nnat, nnat_p);

        auto oo = LLVMBuildLoad2(b, pointer, byte_gep(vm_p, (SQInteger)offsetof(SQVM, _openouters), "oop"), "oo");
        auto fast_ret = LLVMBuildAnd(b,
            LLVMBuildICmp(b, LLVMIntEQ, st, integer(SQ_JIT_NATIVE_RETURNED), "isret"),
            LLVMBuildICmp(b, LLVMIntEQ, oo, LLVMConstNull(pointer), "nooo"), "fr");

        auto fpop_bb = LLVMAppendBasicBlockInContext(c, fn, "dcfp");
        auto epil_bb = LLVMAppendBasicBlockInContext(c, fn, "dce");
        LLVMBuildCondBr(b, fast_ret, fpop_bb, epil_bb);

        LLVMPositionBuilderAtEnd(b, fpop_bb);
        // Reload _callsstack after call in case callee triggered GrowCallStack()!
        auto cstk2 = LLVMBuildLoad2(b, pointer, byte_gep(vm_p, (SQInteger)offsetof(SQVM, _callsstack), "cstk2p"), "cstk2");
        auto nci2 = LLVMBuildGEP2(b, i8, cstk2, &ci_off, 1, "nci2");
        auto nci2_clo = byte_gep(nci2, (SQInteger)offsetof(SQVM::CallInfo, _closure), "cclo2p");
        null_slot_fast(nci2_clo);
        auto prev_css_off = LLVMBuildMul(b, LLVMBuildSub(b, css, integer(1), "pcss"), integer((SQInteger)sizeof(SQVM::CallInfo)), "pcio");
        auto prev_ci2 = LLVMBuildGEP2(b, i8, cstk2, &prev_css_off, 1, "pci2");
        LLVMBuildStore(b, css, css_p);
        LLVMBuildStore(b, prev_ci2, ci_vp);
        LLVMBuildStore(b, prev_sb, sb_p);
        LLVMBuildStore(b, prev_top, top_p);
        // Recompute after the call in case it relocated the value stack.
        reload_svals();
        LLVMBuildStore(b, stack_slot_ptr(prev_sb), regs_p);
        LLVMBuildBr(b, done_bb);

        LLVMBasicBlockRef fail_bb = err_bb;
        if(release_on_err) {
            fail_bb = LLVMAppendBasicBlockInContext(c, fn, "dcerr");
        }

        auto susp_bb = LLVMAppendBasicBlockInContext(c, fn, "dcsusp");

        LLVMPositionBuilderAtEnd(b, epil_bb);
        auto eok = helper_call((uintptr_t)&gen_direct_call_epilogue, word, {vm_p, clo_ptr, newbase, integer(nargs), st, call_res_alloca});
        reload_svals();
        auto epil_sp_bb = LLVMAppendBasicBlockInContext(c, fn, "dcesp");
        LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, eok, integer(1), "eok1"), done_bb, epil_sp_bb);
        LLVMPositionBuilderAtEnd(b, epil_sp_bb);
        LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, eok, integer(2), "eok2"), susp_bb, fail_bb);

        // SLOW FALLBACK CALL PATH (uncompiled callee, stack grow, debug hook, etc.)
        LLVMPositionBuilderAtEnd(b, slow_bb);
        auto sok = helper_call((uintptr_t)&gen_call_closure_direct, word, {vm_p, clo_ptr, newbase, integer(nargs), call_res_alloca, integer(call_dst)});
        reload_svals();
        auto slow_sp_bb = LLVMAppendBasicBlockInContext(c, fn, "dcssp");
        LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, sok, integer(1), "sok1"), done_bb, slow_sp_bb);
        LLVMPositionBuilderAtEnd(b, slow_sp_bb);
        LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, sok, integer(2), "sok2"), susp_bb, fail_bb);

        LLVMPositionBuilderAtEnd(b, susp_bb);
        if(F.parent == nullptr) {
            SQInteger next_ip = ip + 1 < F.plan.p->_ninstructions ? ip + 1 : ip;
            emit_materialize_vinsts_cold(F, next_ip);
            materialize_live_at(F, next_ip, F.plan.out_ft[ip], call_dst >= 0 ? call_dst : 255);
        }
        copy_slot_fast(out_p, call_res_alloca);
        null_slot_fast(call_res_alloca);
        LLVMBuildRet(b, integer(SQ_JIT_NATIVE_SUSPENDED));

        if(release_on_err) {
            LLVMPositionBuilderAtEnd(b, fail_bb);
            auto r_p = byte_gep(release_on_err, (SQInteger)offsetof(SQRefCounted, _uiRef), "rerp");
            auto r_v = LLVMBuildSub(b, LLVMBuildLoad2(b, word, r_p, "rerv"), integer(1), "rerv1");
            LLVMBuildStore(b, r_v, r_p);
            auto rel_bb = LLVMAppendBasicBlockInContext(c, fn, "dcrel");
            LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, r_v, integer(0), "rerz"), rel_bb, err_bb);
            LLVMPositionBuilderAtEnd(b, rel_bb);
            helper_call((uintptr_t)&gen_release_ref, void_ty, {release_on_err});
            LLVMBuildBr(b, err_bb);
        }

        LLVMPositionBuilderAtEnd(b, done_bb);
        epoch_dirty = true;
    }

    // Check if an inlined child plan only uses inline LLVM IR ops (no C++ helpers reading stack[sbase+reg]).
    static bool plan_uses_frame_helpers(const ProtoPlan &pl) {
        SQFunctionProto *fp = pl.p;
        SQJitFeedback *fb = fp->_jit ? fp->_jit->_feedback : nullptr;
        for(SQInteger ip = 0; ip < fp->_ninstructions; ++ip) {
            if(pl.skip_prep[ip] || pl.skip_key_load[ip]) continue;
            const auto &i = fp->_instructions[ip];
            switch(i.op) {
            case _OP_LINE: case _OP_LOAD: case _OP_DLOAD: case _OP_LOADINT: case _OP_LOADBOOL:
            case _OP_LOADFLOAT: case _OP_LOADNULLS: case _OP_MOVE: case _OP_DMOVE:
            case _OP_INCL: case _OP_PINCL: case _OP_BITW: case _OP_BWNOT: case _OP_NOT:
            case _OP_JMP: case _OP_RETURN: case _OP_GETOUTER: case _OP_SETOUTER:
                break;
            case _OP_NEG:
                if(pl.in_ft[ip][i._arg1] != FT_INT && pl.in_ft[ip][i._arg1] != FT_FLOAT) return true;
                break;
            case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD:
                if(!is_unboxed(pl.out_ft[ip][i._arg0])) return true;
                break;
            case _OP_EQ: case _OP_NE: {
                if(pl.typeof_eq[ip].src_reg >= 0 && is_unboxed(pl.in_ft[ip][pl.typeof_eq[ip].src_reg])) break;
                if(ip + 1 < fp->_ninstructions && pl.const_jz[ip + 1] != 0) break;
                FlowType lr = pl.in_ft[ip][i._arg2];
                FlowType rr = i._arg3 ? ft_of_mask(sqjit_type_mask_of(sq_type(fp->_literals[i._arg1]))) : pl.in_ft[ip][i._arg1];
                bool rhs_null = i._arg3 && sq_type(fp->_literals[i._arg1]) == OT_NULL;
                if(!((lr == FT_INT && rr == FT_INT) ||
                     ((lr == FT_FLOAT || lr == FT_INT) && (rr == FT_FLOAT || rr == FT_INT)) ||
                     (lr == FT_BOXED && rhs_null))) return true;
                break;
            }
            case _OP_CMP: case _OP_JCMP: {
                SQInteger r1 = (i.op == _OP_CMP) ? i._arg1 : i._arg0;
                FlowType lr = pl.in_ft[ip][i._arg2], rr = pl.in_ft[ip][r1];
                if(i._arg3 == CMP_3W || !((lr == FT_INT || lr == FT_FLOAT) && (rr == FT_INT || rr == FT_FLOAT))) return true;
                break;
            }
            case _OP_JZ:
                if(!is_unboxed(pl.in_ft[ip][i._arg0])) return true;
                break;
            case _OP_AND: case _OP_OR:
                if(!is_unboxed(pl.in_ft[ip][i._arg2])) return true;
                break;
            case _OP_GETK: case _OP_GET: {
                if(!pl.member_shapes[ip].empty()) break;
                if(fb && ip < (SQInteger)fb->sites.size() && fb->sites[ip].lhs_types == 0) break;
                bool is_k = (i.op == _OP_GETK);
                bool fb_arr = (fb && ip < (SQInteger)fb->sites.size() &&
                               fb->sites[ip].lhs_types == SQ_FB_ARRAY && fb->sites[ip].rhs_types == SQ_FB_INT);
                if(fb_arr && ((is_k && sq_type(fp->_literals[i._arg1]) == OT_INTEGER) ||
                              (!is_k && pl.in_ft[ip][i._arg2] == FT_INT))) break;
                return true;
            }
            case _OP_PREPCALL: case _OP_PREPCALLK:
                if(prep_feeds_cold_call(pl, ip)) break;
                return true;
            case _OP_SET:
                if(pl.member_shapes[ip].empty()) return true;
                break;
            case _OP_CALL: case _OP_TAILCALL: {
                auto k = pl.call_specs[ip].kind;
                if(k == CallSiteSpec::CS_LEN || k == CallSiteSpec::CS_TOFLOAT || k == CallSiteSpec::CS_TOINT ||
                   k == CallSiteSpec::CS_TOSTR || k == CallSiteSpec::CS_NATIVE_MATH ||
                   k == CallSiteSpec::CS_CLASS_CONSTRUCT ||
                   k == CallSiteSpec::CS_METHOD_DIRECT ||
                   k == CallSiteSpec::CS_CLOSURE_PROTO_DIRECT) break;
                if(k == CallSiteSpec::CS_GENERAL && fb && ip < (SQInteger)fb->sites.size() && fb->sites[ip].call_count == 0) break;
                return true;
            }
            default:
                return true;
            }
        }
        return false;
    }

    // Check if an inlined constructor plan has zero possible runtime deopts on reachable paths.
    static bool ctor_is_deopt_free(const ProtoPlan &pl, SQClass *cls) {
        SQFunctionProto *fp = pl.p;
        for(SQInteger ip = 0; ip < fp->_ninstructions; ++ip) {
            if(!pl.reachable[ip] || pl.skip_prep[ip] || pl.skip_key_load[ip]) continue;
            const auto &i = fp->_instructions[ip];
            switch(i.op) {
            case _OP_LINE: case _OP_LOAD: case _OP_DLOAD: case _OP_LOADINT: case _OP_LOADBOOL:
            case _OP_LOADFLOAT: case _OP_LOADNULLS: case _OP_MOVE: case _OP_DMOVE:
            case _OP_JMP: case _OP_RETURN: case _OP_NOT:
                break;
            case _OP_JZ:
                if(pl.const_jz[ip] == 0 && !is_unboxed(pl.in_ft[ip][i._arg0])) return false;
                break;
            case _OP_EQ: case _OP_NE: {
                if(pl.typeof_eq[ip].src_reg >= 0 && is_unboxed(pl.in_ft[ip][pl.typeof_eq[ip].src_reg])) break;
                if(ip + 1 < fp->_ninstructions && pl.const_jz[ip + 1] != 0) break;
                FlowType lr = pl.in_ft[ip][i._arg2];
                FlowType rr = i._arg3 ? ft_of_mask(sqjit_type_mask_of(sq_type(fp->_literals[i._arg1]))) : pl.in_ft[ip][i._arg1];
                bool rhs_null = i._arg3 && sq_type(fp->_literals[i._arg1]) == OT_NULL;
                if(!((lr == FT_INT && rr == FT_INT) ||
                     ((lr == FT_FLOAT || lr == FT_INT) && (rr == FT_FLOAT || rr == FT_INT)) ||
                     (lr == FT_BOXED && rhs_null))) return false;
                break;
            }
            case _OP_SET: {
                if(i._arg1 != 0 || pl.member_shapes[ip].empty()) return false;
                bool has_cls = false;
                for(const auto &ps : pl.member_shapes[ip]) if(ps.cls == cls) { has_cls = true; break; }
                if(!has_cls) return false;
                break;
            }
            case _OP_CALL: {
                const auto &cs = pl.call_specs[ip];
                if(cs.kind == CallSiteSpec::CS_TOFLOAT || cs.kind == CallSiteSpec::CS_TOINT) {
                    FlowType rf = pl.in_ft[cs.prep_ip][cs.recv_reg];
                    if(rf != FT_INT && rf != FT_FLOAT) return false;
                    break;
                }
                return false;
            }
            case _OP_INSTANCEOF:
                if(ip + 1 < fp->_ninstructions && pl.const_jz[ip + 1] == 2) break;
                return false;
            default:
                return false;
            }
        }
        return true;
    }

    // Check if an inlined constructor can execute entirely on a virtual instance (scalar fields only).
    static bool ctor_is_virtualizable(const ProtoPlan &pl, SQClass *cls) {
        if(!is_virtualizable_class(cls) || !ctor_is_deopt_free(pl, cls)) return false;
        SQFunctionProto *fp = pl.p;
        for(SQInteger ip = 0; ip < fp->_ninstructions; ++ip) {
            if(!pl.reachable[ip] || pl.skip_prep[ip] || pl.skip_key_load[ip]) continue;
            const auto &i = fp->_instructions[ip];
            if(i.op == _OP_SET) {
                if(!is_unboxed(pl.in_ft[ip][i._arg3])) return false;
            }
        }
        return true;
    }

    // Check if a plan has purely straight-line control flow (every reachable op dominates return).
    static bool plan_is_straight_line(const ProtoPlan &pl) {
        SQFunctionProto *fp = pl.p;
        for(SQInteger ip = 0; ip < fp->_ninstructions; ++ip) {
            if(!pl.reachable[ip]) continue;
            const auto &i = fp->_instructions[ip];
            switch(i.op) {
            case _OP_JZ:
                if(pl.const_jz[ip] == 0) return false;
                break;
            case _OP_JCMP: case _OP_AND: case _OP_OR: case _OP_FOREACH: case _OP_POSTFOREACH:
                return false;
            case _OP_JMP:
                if(i._arg1 < 0) return false;
                break;
            default:
                break;
            }
        }
        return true;
    }

    // Check if an unskipped _OP_PREPCALL/_OP_PREPCALLK in an inlined callee feeds a cold unexecuted call (call_count == 0).
    static bool prep_feeds_cold_call(const ProtoPlan &pl, SQInteger prep_ip) {
        SQFunctionProto *fp = pl.p;
        SQJitFeedback *fb = fp->_jit ? fp->_jit->_feedback : nullptr;
        if(!fb) return false;
        const auto &pi = fp->_instructions[prep_ip];
        for(SQInteger cip = prep_ip + 1; cip < fp->_ninstructions; ++cip) {
            if(pl.analysis.leaders[cip]) break;
            const auto &ci = fp->_instructions[cip];
            if((ci.op == _OP_CALL || ci.op == _OP_TAILCALL) && ci._arg1 == pi._arg0) {
                return pl.call_specs[cip].kind == CallSiteSpec::CS_GENERAL &&
                       cip < (SQInteger)fb->sites.size() && fb->sites[cip].call_count == 0;
            }
            if(pl.analysis.facts[cip].writes.test(pi._arg0)) break;
        }
        return false;
    }

    // Check if a read-only parameter in an inlined callee only has non-escaping virtual uses
    // (field reads with member_shapes, elided recv_reg, or cold unexecuted deopt sites).
    static bool param_never_escapes_in_plan(const ProtoPlan &pl, SQInteger param_r) {
        if(param_r < 0 || param_r >= pl.p->_stacksize) return false;
        if(pl.param_written[param_r] || pl.captured[param_r]) return false;
        SQFunctionProto *fp = pl.p;
        SQJitFeedback *fb = fp->_jit ? fp->_jit->_feedback : nullptr;
        for(SQInteger ip = 0; ip < fp->_ninstructions; ++ip) {
            if(!pl.reachable[ip] || pl.skip_prep[ip] || pl.skip_key_load[ip]) continue;
            if(!pl.analysis.facts[ip].reads.test(param_r)) continue;
            const auto &i = fp->_instructions[ip];
            if(i.op == _OP_GETK && i._arg2 == param_r) {
                if(!pl.member_shapes[ip].empty()) continue;
                if(fb && ip < (SQInteger)fb->sites.size() && fb->sites[ip].lhs_types == 0) continue;
                return false;
            }
            if(i.op == _OP_GET && i._arg1 == param_r && i._arg2 != param_r) {
                if(!pl.member_shapes[ip].empty()) continue;
                if(fb && ip < (SQInteger)fb->sites.size() && fb->sites[ip].lhs_types == 0) continue;
                return false;
            }
            if((i.op == _OP_PREPCALLK || i.op == _OP_PREPCALL) && prep_feeds_cold_call(pl, ip)) {
                continue;
            }
            if(i.op == _OP_CALL || i.op == _OP_TAILCALL) {
                const auto &cs = pl.call_specs[ip];
                if(cs.kind == CallSiteSpec::CS_GENERAL && fb && ip < (SQInteger)fb->sites.size() && fb->sites[ip].call_count == 0)
                    continue;
                bool used_as_arg = false;
                for(SQInteger a = 1; a < i._arg3; ++a) if(i._arg2 + a == param_r) { used_as_arg = true; break; }
                if(!used_as_arg && i._arg1 != param_r &&
                   ((cs.kind == CallSiteSpec::CS_CLASS_CONSTRUCT || cs.kind == CallSiteSpec::CS_NATIVE_MATH) &&
                    cs.prep_ip >= 0 && cs.recv_reg == param_r)) {
                    continue;
                }
                return false;
            }
            if((i.op == _OP_EQ || i.op == _OP_NE) && i._arg3 && sq_type(fp->_literals[i._arg1]) == OT_NULL && i._arg2 == param_r) {
                continue;
            }
            if(i.op == _OP_JZ && i._arg0 == param_r) {
                continue;
            }
            if(i.op == _OP_INSTANCEOF && i._arg2 == param_r && i._arg1 != param_r) {
                continue;
            }
            return false;
        }
        return true;
    }

    // Detect if a callee proto uniformly returns a freshly constructed virtualizable SQClass* on every path.
    SQClass *proto_uniform_vinst_return_class(SQFunctionProto *cfp, SQInteger depth) {
        if(depth >= 4 || !cfp) return nullptr;
        SQJitFeedback *fb = cfp->_jit ? cfp->_jit->_feedback : nullptr;
        if(!fb) return nullptr;
        SQClass *res_cls = nullptr;
        const SQInteger N = cfp->_ninstructions;
        for(SQInteger ip = 0; ip < N; ++ip) {
            const auto &i = cfp->_instructions[ip];
            if(i.op == _OP_RETURN) {
                // Skip compiler-emitted unreachable trailing `_OP_RETURN 255` at end of function!
                if(ip == N - 1 && i._arg0 == 255 && ip > 0) {
                    SQInteger pip = ip - 1;
                    while(pip > 0 && cfp->_instructions[pip].op == _OP_LINE) --pip;
                    auto prev_op = cfp->_instructions[pip].op;
                    if(prev_op == _OP_TAILCALL || prev_op == _OP_RETURN || prev_op == _OP_JMP || prev_op == _OP_THROW) {
                        bool targeted = false;
                        for(SQInteger j = 0; j < ip; ++j) {
                            const auto &ji = cfp->_instructions[j];
                            if((ji.op == _OP_JMP || ji.op == _OP_JZ || ji.op == _OP_JCMP ||
                                ji.op == _OP_AND || ji.op == _OP_OR || ji.op == _OP_FOREACH) &&
                               j + 1 + ji._arg1 >= pip + 1 && j + 1 + ji._arg1 <= ip) { targeted = true; break; }
                            if(ji.op == _OP_POSTFOREACH && j + ji._arg1 >= pip + 1 && j + ji._arg1 <= ip) { targeted = true; break; }
                        }
                        if(!targeted) continue;
                    }
                }
                return nullptr;
            }
            if(i.op == _OP_TAILCALL) {
                if(ip >= (SQInteger)fb->sites.size()) return nullptr;
                const auto &sf = fb->sites[ip];
                if(sf.call_count == 0) continue; // Cold unexecuted tailcall -> deopts before returning!
                if(sf.call_count != 1 || sq_type(sf.calls[0].weak_target) != OT_WEAKREF) return nullptr;
                const SQObject &to = _weakref(sf.calls[0].weak_target)->_obj;
                SQClass *c = nullptr;
                if(sq_type(to) == OT_CLASS) {
                    c = _class(to);
                    if(!is_virtualizable_class(c)) return nullptr;
                } else if(sq_type(to) == OT_CLOSURE) {
                    c = proto_uniform_vinst_return_class(_closure(to)->_function, depth + 1);
                    if(!c) return nullptr;
                } else {
                    return nullptr;
                }
                if(res_cls && res_cls != c) return nullptr;
                res_cls = c;
            }
        }
        return res_cls;
    }

    SQClass *plan_uniform_vinst_return_class(const ProtoPlan &pl, SQInteger depth) {
        if(depth >= 4) return nullptr;
        SQFunctionProto *fp = pl.p;
        SQJitFeedback *fb = fp->_jit ? fp->_jit->_feedback : nullptr;
        SQClass *res_cls = nullptr;
        for(SQInteger ip = 0; ip < fp->_ninstructions; ++ip) {
            if(!pl.reachable[ip]) continue;
            const auto &i = fp->_instructions[ip];
            if(i.op == _OP_RETURN) return nullptr;
            if(i.op == _OP_TAILCALL) {
                const auto &cs = pl.call_specs[ip];
                SQClass *c = nullptr;
                if(cs.kind == CallSiteSpec::CS_GENERAL && fb && ip < (SQInteger)fb->sites.size() && fb->sites[ip].call_count == 0) {
                    continue; // Cold unexecuted tailcall -> deopts before returning!
                }
                if(cs.kind == CallSiteSpec::CS_CLASS_CONSTRUCT) {
                    c = cs.targets[0].first;
                    if(!is_virtualizable_class(c)) return nullptr;
                } else if(cs.kind == CallSiteSpec::CS_METHOD_DIRECT && cs.targets.size() == 1) {
                    c = proto_uniform_vinst_return_class(cs.targets[0].second->_function, depth + 1);
                    if(!c) return nullptr;
                } else if(cs.kind == CallSiteSpec::CS_CLOSURE_PROTO_DIRECT) {
                    c = proto_uniform_vinst_return_class(cs.target_proto, depth + 1);
                    if(!c) return nullptr;
                } else {
                    return nullptr;
                }
                if(res_cls && res_cls != c) return nullptr;
                res_cls = c;
            }
        }
        return res_cls;
    }
    bool can_inline_callee(SQFunctionProto *cfp, SQInteger depth, bool allow_defaults = false) {
        if(depth >= 6 || !cfp) return false;
        if(cfp->_bgenerator || cfp->_varparams || (!allow_defaults && cfp->_ndefaultparams)) return false;
        SQInteger max_insns = allow_defaults ? 95 : 80;
        if(cfp->_ninstructions <= 0 || cfp->_ninstructions > max_insns || cfp->_stacksize > 48) return false;
        if(total_inlined_insns + cfp->_ninstructions > 384) return false;
        if(!proto_opcodes_supported(cfp, false)) return false;
        for(auto *ap : active_protos) if(ap == cfp) return false;
        if(cfp->_ninstructions > 35) {
            for(SQInteger ip = 0; ip < cfp->_ninstructions; ++ip) {
                const auto &i = cfp->_instructions[ip];
                if(i.op == _OP_NEWOBJ || i.op == _OP_FOREACH || i.op == _OP_POSTFOREACH) return false;
                if((i.op == _OP_JMP || i.op == _OP_JZ || i.op == _OP_JCMP) && i._arg1 < 0) return false;
            }
        }
        return true;
    }

    // Verify recursively that an inline candidate has NO non-inlined calls (so vm->ci callstack stays exact!).
    bool proto_can_inline_fully(SQFunctionProto *cfp, SQInteger depth, SQInteger &budget, bool allow_defaults = false) {
        if(!can_inline_callee(cfp, depth, allow_defaults)) return false;
        if(budget + cfp->_ninstructions > 384) return false;
        SQBytecodeAnalysis an;
        if(!an.Build(cfp->_instructions, cfp->_ninstructions, cfp->_stacksize)) return false;
        SQJitFeedback *fb = cfp->_jit ? cfp->_jit->_feedback : nullptr;
        auto lit_is_str = [&](SQInteger lidx, const char *s, size_t n) -> bool {
            if(lidx < 0 || lidx >= cfp->_nliterals || sq_type(cfp->_literals[lidx]) != OT_STRING) return false;
            SQString *ls = _string(cfp->_literals[lidx]);
            return (size_t)ls->_len == n && std::memcmp(ls->_val, s, n) == 0;
        };
        budget += cfp->_ninstructions;
        active_protos.push_back(cfp);
        bool ok = true;
        for(SQInteger ip = 0; ip < cfp->_ninstructions && ok; ++ip) {
            const auto &i = cfp->_instructions[ip];
            if(i.op == _OP_ADD || i.op == _OP_SUB || i.op == _OP_MUL || i.op == _OP_DIV || i.op == _OP_MOD) {
                if(fb && ip < (SQInteger)fb->sites.size() && (fb->sites[ip].lhs_types & SQ_FB_INSTANCE)) {
                    ok = false; break;
                }
                continue;
            }
            if(i.op != _OP_CALL && i.op != _OP_TAILCALL) continue;
            // Check builtin shortcuts first
            SQInteger prep = ip - 1;
            while(prep >= 0) {
                if(an.leaders[prep + 1]) { prep = -1; break; }
                if(an.facts[prep].writes.test(i._arg1)) break;
                if(an.facts[prep].writes.test(i._arg2)) { prep = -1; break; }
                --prep;
            }
            bool is_builtin = false;
            if(prep >= 0 && i.op == _OP_CALL) {
                const auto &pi = cfp->_instructions[prep];
                if(pi.op == _OP_PREPCALLK && pi._arg0 == i._arg1 && pi._arg3 == i._arg2 && pi._arg0 != pi._arg3) {
                    if((i._arg3 == 1 && (lit_is_str(pi._arg1, "len", 3) || lit_is_str(pi._arg1, "tofloat", 7) ||
                                         lit_is_str(pi._arg1, "tointeger", 9) || lit_is_str(pi._arg1, "tostring", 8))) ||
                       (i._arg3 == 2 && lit_is_str(pi._arg1, "append", 6))) {
                        is_builtin = true;
                    }
                }
            }
            if(is_builtin) continue;
            // Otherwise, must have monomorphic/polymorphic feedback targets that can ALL inline!
            // Cold unexecuted call sites (call_count == 0) inside an inlined callee emit a cold deopt.
            if(!fb || ip >= (SQInteger)fb->sites.size()) { ok = false; break; }
            const auto &sf = fb->sites[ip];
            if(sf.call_count == 0) continue;
            if(sf.call_count > SQ_JIT_FB_MAX_POLY) { ok = false; break; }
            for(uint8_t k = 0; k < sf.call_count; ++k) {
                const auto &ce = sf.calls[k];
                if(sq_type(ce.weak_target) != OT_WEAKREF) { ok = false; break; }
                const SQObject &to = _weakref(ce.weak_target)->_obj;
                if(sq_type(to) == OT_NATIVECLOSURE && sf.call_count == 1) {
                    SQNativeClosure *nc = _nativeclosure(to);
                    if(!nc->_env && nc->_function) {
                        SQInteger exp_n = -1;
                        if(const SQNativeMathSpec *ms = sq_native_math_spec(nc->_function)) {
                            exp_n = ms->nargs + 1;
                        } else {
                            int ek = sq_stdmath_extra_kind(nc->_function);
                            if(ek == 1 || ek == 6 || ek == 7 || ek == 8 || ek == 10 || ek == 11) exp_n = 2;
                            else if(ek == 2 || ek == 3 || ek == 9) exp_n = 3;
                            else if(ek == 4 || ek == 5) exp_n = 4;
                        }
                        if(exp_n == i._arg3) continue;
                    }
                    ok = false; break;
                }
                if(sq_type(to) == OT_CLASS && sf.call_count == 1) {
                    SQClass *cls = _class(to);
                    SQObjectPtr ctor_obj;
                    if(cls->_locked && cls->GetConstructor(ctor_obj) && sq_type(ctor_obj) == OT_CLOSURE) {
                        SQClosure *ctor = _closure(ctor_obj);
                        SQFunctionProto *ctor_fp = ctor->_function;
                        SQInteger min_a = ctor_fp->_nparameters - ctor_fp->_ndefaultparams;
                        if(!ctor->_env && i._arg3 >= min_a && i._arg3 <= ctor_fp->_nparameters &&
                           ctor_fp->_jit && ctor_fp->_jit->_feedback &&
                           can_inline_callee(ctor_fp, depth + 1, true) &&
                           budget + ctor_fp->_ninstructions <= 384) {
                            budget += ctor_fp->_ninstructions;
                            continue;
                        }
                    }
                    ok = false; break;
                }
                if(sq_type(to) != OT_CLOSURE) { ok = false; break; }
                SQClosure *tc = _closure(to);
                SQInteger tc_min = tc->_function->_nparameters - tc->_function->_ndefaultparams;
                if(tc->_env || i._arg3 < tc_min || i._arg3 > tc->_function->_nparameters) { ok = false; break; }
                if(!proto_can_inline_fully(tc->_function, depth + 1, budget, true)) { ok = false; break; }
            }
        }
        active_protos.pop_back();
        return ok;
    }

    bool emit_frame_body_inner(FrameState &F, SQInteger depth) {
        SQFunctionProto *p = F.plan.p;
        const SQInteger N = p->_ninstructions;
        const SQInteger S = p->_stacksize;
        SQJitFeedback *fb = (p->_jit) ? p->_jit->_feedback : nullptr;

        if(F.plan.needs_epoch) global_needs_epoch = true;
        if(F.plan.uses_float) global_uses_float = true;
        if(F.slot_offset + S > max_needed_slots) max_needed_slots = F.slot_offset + S;

        if(F.uval.empty()) {
            F.uval.assign(S, nullptr);
            for(SQInteger r = 0; r < S; ++r) {
                if(F.plan.ever_unboxed[r]) {
                    F.uval[r] = make_alloca(word, ("u_" + std::to_string(depth) + "_" + std::to_string(r)).c_str());
                    LLVMBuildStore(b, integer(0), F.uval[r]);
                }
            }
        }
        if(F.dirty_boxed.empty()) F.dirty_boxed.assign(S, false);
        if(F.dirty_rc.empty()) F.dirty_rc.assign(S, false);
        if(F.vinst.empty()) F.vinst.assign(S, nullptr);
        if(F.known_inst_cls.empty()) F.known_inst_cls.assign(S, nullptr);
        if(F.known_inst_ptr.empty()) F.known_inst_ptr.assign(S, nullptr);
        F.block_in_vinst.assign(N, {});
        F.join_vinst.assign(N, {});
        F.block_in_kcls.assign(N, {});
        F.block_in_kptr.assign(N, {});
        F.block_in_ep_dirty.assign(N, false);
        F.deopt_bbs.assign(N, nullptr);

        // Compute forward-join PHI VInsts: for any non-loop-header join block `succ` where EVERY
        // incoming edge delivers a virtualizable `SQClass*` in register `r` (without live aliasing),
        // pre-allocate a merged `VInst` so `if`/`else` diamonds keep vectors/quaternions in registers!
        {
            std::vector<bool> is_loop_hdr(N, false);
            for(SQInteger ip = 0; ip < N; ++ip) {
                if(!F.plan.reachable[ip]) continue;
                const auto &i = p->_instructions[ip];
                if((i.op == _OP_JMP || i.op == _OP_JZ || i.op == _OP_JCMP ||
                    i.op == _OP_AND || i.op == _OP_OR || i.op == _OP_FOREACH) && i._arg1 < 0) {
                    SQInteger tgt = ip + 1 + i._arg1;
                    if(tgt >= 0 && tgt < N) is_loop_hdr[tgt] = true;
                } else if(i.op == _OP_POSTFOREACH && i._arg1 <= 0) {
                    SQInteger tgt = ip + i._arg1;
                    if(tgt >= 0 && tgt < N) is_loop_hdr[tgt] = true;
                }
            }
            SQClass *const VBOT = reinterpret_cast<SQClass *>(1);
            std::vector<std::vector<SQClass *>> vin_cls(N, std::vector<SQClass *>(S, nullptr));
            for(SQInteger r = 0; r < S; ++r) {
                vin_cls[0][r] = F.vinst[r] ? F.vinst[r]->cls : VBOT;
            }
            auto meet_edge = [&](SQInteger dst, const std::vector<SQClass *> &st) {
                if(dst < 0 || dst >= N || !F.plan.reachable[dst]) return;
                for(SQInteger r = 0; r < S; ++r) {
                    if(!F.plan.analysis.live_in[dst].test(r)) continue;
                    SQClass *v = st[r] ? st[r] : VBOT;
                    if(vin_cls[dst][r] == nullptr) vin_cls[dst][r] = v;
                    else if(vin_cls[dst][r] != v) vin_cls[dst][r] = VBOT;
                }
            };
            for(SQInteger ip = 0; ip < N; ++ip) {
                if(!F.plan.reachable[ip]) continue;
                std::vector<SQClass *> cur = vin_cls[ip];
                if(is_loop_hdr[ip]) cur.assign(S, VBOT);
                const auto &i = p->_instructions[ip];
                if(!F.plan.skip_prep[ip] && !F.plan.skip_key_load[ip]) {
                    // Any register copied via _OP_MOVE while src remains live is aliased -> VBOT
                    if(i.op == _OP_MOVE) {
                        bool src_still_live = (ip + 1 < N && F.plan.analysis.live_in[ip + 1].test(i._arg1));
                        if(src_still_live) {
                            cur[i._arg0] = VBOT;
                            cur[i._arg1] = VBOT;
                        } else {
                            cur[i._arg0] = cur[i._arg1];
                        }
                    } else if(i.op == _OP_CALL && i._arg0 != 255 && !is_unboxed(F.plan.out_ft[ip][i._arg0])) {
                        const auto &cs = F.plan.call_specs[ip];
                        SQClass *rc = nullptr;
                        if(cs.kind == CallSiteSpec::CS_CLASS_CONSTRUCT && is_virtualizable_class(cs.targets[0].first)) {
                            rc = cs.targets[0].first;
                        } else if(cs.kind == CallSiteSpec::CS_METHOD_DIRECT && cs.targets.size() == 1) {
                            rc = proto_uniform_vinst_return_class(cs.targets[0].second->_function, 0);
                        }
                        cur[i._arg0] = rc ? rc : VBOT;
                    } else if((i.op == _OP_ADD || i.op == _OP_SUB || i.op == _OP_MUL || i.op == _OP_DIV) &&
                              F.plan.arith_mm[ip].cls != nullptr && !is_unboxed(F.plan.in_ft[ip][i._arg2])) {
                        SQClass *rc = proto_uniform_vinst_return_class(F.plan.arith_mm[ip].mm->_function, 0);
                        cur[i._arg0] = rc ? rc : VBOT;
                    } else {
                        for(SQInteger r = 0; r < S; ++r) {
                            if(F.plan.analysis.facts[ip].writes.test(r)) cur[r] = VBOT;
                        }
                    }
                }
                if(i.op == _OP_JMP) {
                    meet_edge(ip + 1 + i._arg1, cur);
                } else if(i.op == _OP_JZ) {
                    if(F.plan.const_jz[ip] == 1) meet_edge(ip + 1, cur);
                    else if(F.plan.const_jz[ip] == 2) meet_edge(ip + 1 + i._arg1, cur);
                    else { meet_edge(ip + 1, cur); meet_edge(ip + 1 + i._arg1, cur); }
                } else if(i.op == _OP_JCMP) {
                    meet_edge(ip + 1, cur);
                    meet_edge(ip + 1 + i._arg1, cur);
                } else if(i.op == _OP_AND || i.op == _OP_OR) {
                    meet_edge(ip + 1, cur);
                    std::vector<SQClass *> sc = cur;
                    sc[i._arg0] = VBOT;
                    meet_edge(ip + 1 + i._arg1, sc);
                } else if(i.op == _OP_FOREACH) {
                    meet_edge(ip + 1 + i._arg1, cur);
                    meet_edge(ip + 1, cur);
                    meet_edge(ip + 2, cur);
                } else if(i.op == _OP_RETURN || i.op == _OP_TAILCALL || i.op == _OP_THROW) {
                    // terminal
                } else if(ip + 1 < N) {
                    meet_edge(ip + 1, cur);
                }
            }
            for(SQInteger ip = 1; ip < N; ++ip) {
                if(!F.plan.reachable[ip] || F.plan.pred_count[ip] <= 1 || is_loop_hdr[ip]) continue;
                bool any = false;
                for(SQInteger r = 0; r < S; ++r) {
                    if(vin_cls[ip][r] != nullptr && vin_cls[ip][r] != VBOT &&
                       !is_unboxed(F.plan.in_ft[ip][r]) && !F.plan.captured[r] &&
                       F.plan.analysis.live_in[ip].test(r)) {
                        if(!any) { F.join_vinst[ip].assign(S, nullptr); any = true; }
                        F.join_vinst[ip][r] = alloc_vinst(vin_cls[ip][r]);
                    }
                }
            }
        }

        std::vector<LLVMBasicBlockRef> blocks(N);
        for(SQInteger ip = 0; ip < N; ++ip) {
            blocks[ip] = LLVMAppendBasicBlockInContext(c, fn, ("b" + std::to_string(depth) + "_" + std::to_string(ip)).c_str());
        }
        if(F.known_this_cls == nullptr) {
            for(SQInteger oi : F.plan.guard_class_outers) {
                auto ov_arr = LLVMBuildLoad2(b, pointer, byte_gep(F.clo_v, (SQInteger)offsetof(SQClosure, _outervalues), "govp"), "gov");
                auto ov_sp = byte_gep(ov_arr, oi * (SQInteger)sizeof(SQObjectPtr), "gosp");
                auto outer_p = LLVMBuildLoad2(b, pointer, slot_val_ptr(ov_sp), "gop");
                auto vp = LLVMBuildLoad2(b, pointer, byte_gep(outer_p, (SQInteger)offsetof(SQOuter, _valptr), "gvpp"), "gvp");
                guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(vp), "got"),
                                             LLVMConstInt(tag_ty, OT_CLASS, false), "gocls"), 0);
            }
        }
        LLVMBuildBr(b, blocks[0]);

        auto lit_bits = [&](SQInteger lidx) -> LLVMValueRef {
            SQInteger bits = 0;
            std::memcpy(&bits, &p->_literals[lidx]._unVal, sizeof(bits));
            return integer(bits);
        };
        auto load_u = [&](SQInteger r) { return LLVMBuildLoad2(b, word, F.uval[r], "uv"); };
        auto store_u = [&](SQInteger r, LLVMValueRef v) { LLVMBuildStore(b, v, F.uval[r]); };
        auto store_u_at = [&](SQInteger ip, SQInteger r, LLVMValueRef v) {
            clear_known_inst(F, r);
            if(r >= 0 && r < (SQInteger)F.vinst.size() && F.vinst[r]) {
                F.vinst[r] = nullptr;
            } else if(F.plan.in_ft[ip][r] == FT_BOXED && F.plan.boxed_written[r]) {
                null_slot_fast(slot_ptr(F, r));
            }
            LLVMBuildStore(b, v, F.uval[r]);
        };

        auto emit_store_scalar = [&](SQInteger ip, SQInteger r, SQObjectType ot, LLVMValueRef v) {
            if(r == 255) return;
            if(is_unboxed(F.plan.out_ft[ip][r])) {
                store_u_at(ip, r, v);
            } else {
                clear_vinst(F, r);
                mark_dirty(F, r);
                store_scalar_slot_fast(slot_ptr(F, r), ot, v);
            }
        };

        auto emit_cmp_val = [&](SQInteger ip, SQInteger cmp_op, SQInteger lhs_reg, SQInteger rhs_reg) -> LLVMValueRef {
            FlowType lr = F.plan.in_ft[ip][lhs_reg], rr = F.plan.in_ft[ip][rhs_reg];
            if(lr == FT_INT && rr == FT_INT && cmp_op != CMP_3W) {
                LLVMIntPredicate pred = cmp_op == CMP_L ? LLVMIntSLT : cmp_op == CMP_LE ? LLVMIntSLE :
                                        cmp_op == CMP_G ? LLVMIntSGT : LLVMIntSGE;
                return LLVMBuildICmp(b, pred, load_u(lhs_reg), load_u(rhs_reg), "icmp");
            }
            if((lr == FT_FLOAT || lr == FT_INT) && (rr == FT_FLOAT || rr == FT_INT) && cmp_op != CMP_3W) {
                auto fl = (lr == FT_FLOAT) ? LLVMBuildBitCast(b, load_u(lhs_reg), real, "fl") : LLVMBuildSIToFP(b, load_u(lhs_reg), real, "cl");
                auto fr = (rr == FT_FLOAT) ? LLVMBuildBitCast(b, load_u(rhs_reg), real, "fr") : LLVMBuildSIToFP(b, load_u(rhs_reg), real, "cr");
                return sqjit_llvm_float_order(b, word, cmp_op, fl, fr, lr == rr);
            }
            if(cmp_op != CMP_3W) {
                // Fast inline int/float comparison on boxed slots!
                auto get_tv = [&](SQInteger reg, FlowType ft, LLVMValueRef &to, LLVMValueRef &vo) {
                    if(is_unboxed(ft)) { to = LLVMConstInt(tag_ty, sq_type_of_ft(ft), false); vo = load_u(reg); }
                    else { auto sp = slot_ptr(F, reg); to = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(sp), "ct"); vo = LLVMBuildLoad2(b, word, slot_val_ptr(sp), "cv"); }
                };
                LLVMValueRef lt, lv, rt, rv;
                get_tv(lhs_reg, lr, lt, lv);
                get_tv(rhs_reg, rr, rt, rv);
                auto fi_bb = LLVMAppendBasicBlockInContext(c, fn, "cfi");
                auto slow_bb = LLVMAppendBasicBlockInContext(c, fn, "cslow");
                auto done_bb = LLVMAppendBasicBlockInContext(c, fn, "cdone");
                auto bi = LLVMBuildAnd(b,
                    LLVMBuildICmp(b, LLVMIntEQ, lt, LLVMConstInt(tag_ty, OT_INTEGER, false), "li"),
                    LLVMBuildICmp(b, LLVMIntEQ, rt, LLVMConstInt(tag_ty, OT_INTEGER, false), "ri"), "bi");
                LLVMBuildCondBr(b, bi, fi_bb, slow_bb);
                LLVMPositionBuilderAtEnd(b, fi_bb);
                LLVMIntPredicate pred = cmp_op == CMP_L ? LLVMIntSLT : cmp_op == CMP_LE ? LLVMIntSLE :
                                        cmp_op == CMP_G ? LLVMIntSGT : LLVMIntSGE;
                LLVMBuildStore(b, LLVMBuildZExt(b, LLVMBuildICmp(b, pred, lv, rv, "ic"), word, "icw"), tmp_bool);
                LLVMBuildBr(b, done_bb);
                LLVMPositionBuilderAtEnd(b, slow_bb);
                materialize_slot(F, lhs_reg, lr);
                if(rhs_reg != lhs_reg) materialize_slot(F, rhs_reg, rr);
                auto ok = helper_call((uintptr_t)&gen_cmp_slow, word,
                                      {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(cmp_op),
                                       integer(lhs_reg), integer(rhs_reg), tmp_bool});
                reload_svals();
                check_err(ok);
                LLVMBuildBr(b, done_bb);
                LLVMPositionBuilderAtEnd(b, done_bb);
                return LLVMBuildICmp(b, LLVMIntNE, LLVMBuildLoad2(b, word, tmp_bool, "cb"), integer(0), "cmpt");
            }
            materialize_slot(F, lhs_reg, lr);
            if(rhs_reg != lhs_reg) materialize_slot(F, rhs_reg, rr);
            auto ok = helper_call((uintptr_t)&gen_cmp_slow, word,
                                  {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(cmp_op),
                                   integer(lhs_reg), integer(rhs_reg), tmp_bool});
            reload_svals();
            check_err(ok);
            return LLVMBuildICmp(b, LLVMIntNE, LLVMBuildLoad2(b, word, tmp_bool, "cb"), integer(0), "cmpt");
        };

        // Helper for emitting an inlined call target at ip!
        auto try_emit_inline = [&](SQInteger ip, const SQInstruction &i, SQFunctionProto *cfp,
                                   LLVMValueRef target_clo_v, SQClosure *sample_callee_clo,
                                   SQInteger recv_reg_override, SQInteger deopt_ip, bool &is_tail_terminated,
                                   const SQInteger *arg_regs_override = nullptr, SQInteger nargs_override = -1,
                                   bool force_not_tail = false, bool allow_ret_vinst = true) -> bool {
            SQInteger budget = total_inlined_insns;
            if(!proto_can_inline_fully(cfp, depth + 1, budget, true)) return false;

            SQInteger eff_nargs = (nargs_override >= 0) ? nargs_override : (SQInteger)i._arg3;
            if(eff_nargs < cfp->_nparameters && !sample_callee_clo) return false;
            bool is_tail = !force_not_tail && (i.op == _OP_TAILCALL);
            auto get_parent_reg = [&](SQInteger a) -> SQInteger {
                if(arg_regs_override) return arg_regs_override[a];
                return (a == 0 && recv_reg_override >= 0) ? recv_reg_override : (i._arg2 + a);
            };

            SQInteger first_def = cfp->_nparameters - cfp->_ndefaultparams;
            std::vector<FlowType> arg_fts(cfp->_nparameters, FT_BOXED);
            std::vector<bool> arg_nulls(cfp->_nparameters, false);
            for(SQInteger a = 1; a < eff_nargs; ++a) arg_fts[a] = F.plan.in_ft[ip][get_parent_reg(a)];
            for(SQInteger a = eff_nargs; a < cfp->_nparameters; ++a) {
                const SQObjectPtr &def = sample_callee_clo->_defaultparams[a - first_def];
                arg_fts[a] = ft_of_mask(sqjit_type_mask_of(sq_type(def)));
                if(sq_type(def) == OT_NULL) arg_nulls[a] = true;
            }

            FrameState child;
            if(!build_proto_plan(cfp, nullptr, sample_callee_clo, &arg_fts, tracked_classes, tracked_protos, child.plan,
                                 eff_nargs < cfp->_nparameters ? &arg_nulls : nullptr))
                return false;
            // Verify every CS_CLASS_CONSTRUCT inside this inlined child can ALSO be inlined (deopt-free),
            // so we NEVER fall back to emit_fast_direct_call inside an inlined frame (above vm->_top)!
            bool all_ctors_virtualizable = true;
            for(SQInteger cip = 0; cip < cfp->_ninstructions; ++cip) {
                if(!child.plan.reachable[cip]) continue;
                const auto &ccs = child.plan.call_specs[cip];
                if(ccs.kind == CallSiteSpec::CS_CLASS_CONSTRUCT) {
                    SQClass *ccls = ccs.targets[0].first;
                    SQClosure *cctor = ccs.targets[0].second;
                    SQFunctionProto *ccfp = cctor->_function;
                    const auto &ci = cfp->_instructions[cip];
                    SQInteger fdef = ccfp->_nparameters - ccfp->_ndefaultparams;
                    std::vector<FlowType> ca_fts(ccfp->_nparameters, FT_BOXED);
                    std::vector<bool> ca_nulls(ccfp->_nparameters, false);
                    for(SQInteger ca = 1; ca < ci._arg3; ++ca) ca_fts[ca] = child.plan.in_ft[cip][ci._arg2 + ca];
                    for(SQInteger ca = ci._arg3; ca < ccfp->_nparameters; ++ca) {
                        const SQObjectPtr &def = cctor->_defaultparams[ca - fdef];
                        ca_fts[ca] = ft_of_mask(sqjit_type_mask_of(sq_type(def)));
                        if(sq_type(def) == OT_NULL) ca_nulls[ca] = true;
                    }
                    ProtoPlan cplan;
                    if(!build_proto_plan(ccfp, nullptr, cctor, &ca_fts, tracked_classes, tracked_protos, cplan, &ca_nulls) ||
                       !ctor_is_deopt_free(cplan, ccls)) {
                        return false;
                    }
                    if(!ctor_is_virtualizable(cplan, ccls)) all_ctors_virtualizable = false;
                }
            }

            if(is_tail && F.parent != nullptr && F.ret_uval && child.plan.ret_ft != F.plan.ret_ft) {
                return false;
            }

            child.clo_v = target_clo_v;
            child.slot_offset = F.slot_offset + S;
            child.parent = &F;
            child.call_ip = ip;
            child.call_dst = is_tail ? 255 : (SQInteger)i._arg0;
            child.call_base_reg = i._arg2;
            child.call_nargs = eff_nargs;
            child.is_tailcall = is_tail;
            child.alias_parent_slot.assign(cfp->_stacksize, -1);
            child.dirty_boxed.assign(cfp->_stacksize, false);
            child.dirty_rc.assign(cfp->_stacksize, false);
            child.vinst.assign(cfp->_stacksize, nullptr);
            child.known_inst_cls.assign(cfp->_stacksize, nullptr);
            child.known_inst_ptr.assign(cfp->_stacksize, nullptr);
            child.ret_bb = LLVMAppendBasicBlockInContext(c, fn, ("iret_" + std::to_string(depth + 1) + "_" + std::to_string(ip)).c_str());

            if(is_tail) {
                if(F.parent == nullptr) {
                    child.ret_uval = nullptr;
                    child.ret_box_dst = out_p;
                    child.ret_vinst = nullptr;
                } else {
                    child.ret_uval = F.ret_uval;
                    child.ret_box_dst = F.ret_box_dst;
                    child.ret_vinst = F.ret_vinst;
                }
            } else if(i._arg0 == 255) {
                child.ret_uval = nullptr;
                child.ret_box_dst = nullptr;
                child.ret_vinst = nullptr;
            } else if(is_unboxed(F.plan.out_ft[ip][i._arg0]) && child.plan.ret_ft == F.plan.out_ft[ip][i._arg0]) {
                child.ret_uval = F.uval[i._arg0];
                child.ret_box_dst = nullptr;
                child.ret_vinst = nullptr;
            } else if(allow_ret_vinst && all_ctors_virtualizable &&
                      !is_unboxed(F.plan.out_ft[ip][i._arg0])) {
                if(SQClass *rc = plan_uniform_vinst_return_class(child.plan, 0)) {
                    child.ret_uval = nullptr;
                    child.ret_box_dst = nullptr;
                    child.ret_vinst = alloc_vinst(rc);
                } else {
                    child.ret_uval = nullptr;
                    child.ret_box_dst = raw_slot_ptr(F.slot_offset + i._arg0);
                    child.ret_vinst = nullptr;
                }
            } else {
                child.ret_uval = nullptr;
                child.ret_box_dst = raw_slot_ptr(F.slot_offset + i._arg0);
                child.ret_vinst = nullptr;
            }

            // Allocate child's unboxed allocas & initialize params
            child.uval.assign(cfp->_stacksize, nullptr);
            for(SQInteger r = 0; r < cfp->_stacksize; ++r) {
                if(child.plan.ever_unboxed[r]) {
                    child.uval[r] = make_alloca(word, ("iu_" + std::to_string(depth + 1) + "_" + std::to_string(r)).c_str());
                }
            }

            // Transfer parameters!
            bool allow_alias = !plan_uses_frame_helpers(child.plan);
            bool straight_line = plan_is_straight_line(child.plan);
            for(SQInteger a = 0; a < eff_nargs; ++a) {
                SQInteger parent_r = get_parent_reg(a);
                FlowType cft = child.plan.in_ft[0][a];
                FlowType pft = F.plan.in_ft[ip][parent_r];
                if(is_unboxed(cft)) {
                    if(pft == cft) {
                        LLVMBuildStore(b, load_u(parent_r), child.uval[a]);
                    } else if(is_unboxed(pft)) {
                        // Type mismatch -> deopt at call/prep site!
                        guard_deopt(F, LLVMConstInt(LLVMInt1TypeInContext(c), 0, false), deopt_ip);
                    } else {
                        auto psp = slot_ptr(F, parent_r);
                        guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(psp), "apt"),
                                                     LLVMConstInt(tag_ty, sq_type_of_ft(cft), false), "apok"), deopt_ip);
                        LLVMBuildStore(b, LLVMBuildLoad2(b, word, slot_val_ptr(psp), "apv"), child.uval[a]);
                    }
                } else if(parent_r >= 0 && parent_r < (SQInteger)F.vinst.size() && F.vinst[parent_r]) {
                    if((straight_line || param_never_escapes_in_plan(child.plan, a)) && !child.plan.captured[a]) {
                        child.vinst[a] = F.vinst[parent_r];
                    } else {
                        materialize_vinst(F, F.vinst[parent_r]);
                        if(allow_alias && !child.plan.param_written[a] && !child.plan.captured[a]) {
                            child.alias_parent_slot[a] = parent_r;
                        } else {
                            copy_slot_fast(raw_slot_ptr(child.slot_offset + a), slot_ptr(F, parent_r));
                            child.dirty_boxed[a] = true;
                            child.dirty_rc[a] = true;
                        }
                    }
                } else {
                    if(allow_alias && !child.plan.param_written[a] && !child.plan.captured[a] && !is_unboxed(pft)) {
                        child.alias_parent_slot[a] = parent_r;
                    } else {
                        if(is_unboxed(pft)) {
                            store_scalar_slot_fast(raw_slot_ptr(child.slot_offset + a), sq_type_of_ft(pft), load_u(parent_r));
                        } else {
                            copy_slot_fast(raw_slot_ptr(child.slot_offset + a), slot_ptr(F, parent_r));
                        }
                        child.dirty_boxed[a] = true;
                        child.dirty_rc[a] = true;
                    }
                    if(!is_unboxed(pft) && parent_r >= 0 && parent_r < (SQInteger)F.known_inst_cls.size() && F.known_inst_cls[parent_r]) {
                        set_known_inst(child, a, F.known_inst_cls[parent_r], F.known_inst_ptr[parent_r]);
                    }
                }
            }
            if(eff_nargs < cfp->_nparameters) {
                auto def_arr = LLVMBuildLoad2(b, pointer, byte_gep(target_clo_v, (SQInteger)offsetof(SQClosure, _defaultparams), "idfp"), "idf");
                for(SQInteger a = eff_nargs; a < cfp->_nparameters; ++a) {
                    auto def_sp = byte_gep(def_arr, (a - first_def) * (SQInteger)sizeof(SQObjectPtr), "idsp");
                    FlowType cft = child.plan.in_ft[0][a];
                    if(is_unboxed(cft)) {
                        guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(def_sp), "idt"),
                                                     LLVMConstInt(tag_ty, sq_type_of_ft(cft), false), "idok"), deopt_ip);
                        LLVMBuildStore(b, LLVMBuildLoad2(b, word, slot_val_ptr(def_sp), "idv"), child.uval[a]);
                    } else {
                        copy_slot_fast(raw_slot_ptr(child.slot_offset + a), def_sp);
                        child.dirty_boxed[a] = true;
                        child.dirty_rc[a] = true;
                    }
                }
            }
            for(SQInteger r = cfp->_nparameters; r < cfp->_stacksize; ++r) {
                if(child.uval[r]) LLVMBuildStore(b, integer(0), child.uval[r]);
            }

            SQInteger reach_insns = 0;
            for(SQInteger cip = 0; cip < cfp->_ninstructions; ++cip) if(child.plan.reachable[cip]) reach_insns++;
            total_inlined_insns += reach_insns;
            active_protos.push_back(cfp);
            bool ok = emit_frame_body_inner(child, depth + 1);
            active_protos.pop_back();
            if(!ok) return false;

            LLVMPositionBuilderAtEnd(b, child.ret_bb);
            if(is_tail) {
                cleanup_dirty_boxed(F);
                if(F.parent == nullptr) {
                    LLVMBuildRet(b, integer(SQ_JIT_NATIVE_RETURNED));
                } else {
                    LLVMBuildBr(b, F.ret_bb);
                }
                is_tail_terminated = true;
                return true;
            }
            if(i._arg0 != 255) {
                if(child.ret_vinst) {
                    set_vinst(F, i._arg0, child.ret_vinst);
                } else if(child.ret_uval) {
                    clear_vinst(F, i._arg0);
                    clear_known_inst(F, i._arg0);
                } else {
                    clear_vinst(F, i._arg0);
                    mark_dirty(F, i._arg0);
                    if(is_unboxed(F.plan.out_ft[ip][i._arg0])) {
                        auto dsp = slot_ptr(F, i._arg0);
                        guard_post_unbox(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(dsp), "irt"),
                                                          LLVMConstInt(tag_ty, sq_type_of_ft(F.plan.out_ft[ip][i._arg0]), false), "irtok"), ip, i._arg0);
                        store_u(i._arg0, LLVMBuildLoad2(b, word, slot_val_ptr(dsp), "irv"));
                    }
                }
            }
            is_tail_terminated = false;
            return true;
        };

        // Helper for emitting an inlined, deopt-free constructor (CS_CLASS_CONSTRUCT)!
        auto try_emit_inline_ctor = [&](SQInteger ip, const SQInstruction &i, SQClass *cls, SQClosure *ctor,
                                        SQInteger deopt_ip, bool &is_tail_terminated) -> bool {
            SQFunctionProto *cfp = ctor->_function;
            if(!can_inline_callee(cfp, depth + 1, true)) return false;

            SQInteger first_def = cfp->_nparameters - cfp->_ndefaultparams;
            std::vector<FlowType> arg_fts(cfp->_nparameters, FT_BOXED);
            std::vector<bool> arg_nulls(cfp->_nparameters, false);
            for(SQInteger a = 1; a < i._arg3; ++a) arg_fts[a] = F.plan.in_ft[ip][i._arg2 + a];
            for(SQInteger a = i._arg3; a < cfp->_nparameters; ++a) {
                const SQObjectPtr &def = ctor->_defaultparams[a - first_def];
                arg_fts[a] = ft_of_mask(sqjit_type_mask_of(sq_type(def)));
                if(sq_type(def) == OT_NULL) arg_nulls[a] = true;
            }

            FrameState child;
            if(!build_proto_plan(cfp, nullptr, ctor, &arg_fts, tracked_classes, tracked_protos, child.plan, &arg_nulls))
                return false;
            if(!ctor_is_deopt_free(child.plan, cls)) return false;

            // Validate parameter types BEFORE creating any allocas, basic blocks, or heap allocations!
            for(SQInteger a = 1; a < i._arg3; ++a) {
                FlowType cft = child.plan.in_ft[0][a];
                FlowType pft = F.plan.in_ft[ip][i._arg2 + a];
                if(is_unboxed(cft) && is_unboxed(pft) && pft != cft) return false;
            }

            // Unbox any FT_BOXED parent args that child expects unboxed BEFORE allocating inst_p / vi!
            std::vector<LLVMValueRef> pre_unboxed(i._arg3, nullptr);
            for(SQInteger a = 1; a < i._arg3; ++a) {
                FlowType cft = child.plan.in_ft[0][a];
                FlowType pft = F.plan.in_ft[ip][i._arg2 + a];
                if(is_unboxed(cft) && !is_unboxed(pft)) {
                    auto psp = slot_ptr(F, i._arg2 + a);
                    guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(psp), "capt"),
                                                 LLVMConstInt(tag_ty, sq_type_of_ft(cft), false), "capok"), deopt_ip);
                    pre_unboxed[a] = LLVMBuildLoad2(b, word, slot_val_ptr(psp), "capv");
                }
            }
            // Guard any outer variables assumed to hold OT_CLASS for folded instanceof checks!
            for(SQInteger oi : child.plan.guard_class_outers) {
                auto ov_arr = LLVMBuildLoad2(b, pointer, byte_gep(ptr_const((uintptr_t)ctor), (SQInteger)offsetof(SQClosure, _outervalues), "govp"), "gov");
                auto ov_sp = byte_gep(ov_arr, oi * (SQInteger)sizeof(SQObjectPtr), "gosp");
                auto outer_p = LLVMBuildLoad2(b, pointer, slot_val_ptr(ov_sp), "gop");
                auto vp = LLVMBuildLoad2(b, pointer, byte_gep(outer_p, (SQInteger)offsetof(SQOuter, _valptr), "gvpp"), "gvp");
                guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(vp), "got"),
                                             LLVMConstInt(tag_ty, OT_CLASS, false), "gocls"), deopt_ip);
            }

            bool can_virt = ctor_is_virtualizable(child.plan, cls);
            VInst *vi = nullptr;
            LLVMValueRef inst_p = nullptr;
            if(can_virt && i.op == _OP_TAILCALL && F.ret_vinst != nullptr && F.ret_vinst->cls == cls) {
                vi = F.ret_vinst;
                init_vinst_defaults(vi);
            } else if(can_virt && i.op == _OP_CALL) {
                vi = alloc_vinst(cls);
                init_vinst_defaults(vi);
            } else {
                inst_p = helper_call((uintptr_t)&gen_alloc_inst, pointer, {ptr_const((uintptr_t)cls)});
            }

            child.clo_v = ptr_const((uintptr_t)ctor);
            child.slot_offset = F.slot_offset + S;
            child.parent = &F;
            child.call_ip = ip;
            child.call_dst = 255;
            child.call_base_reg = i._arg2;
            child.call_nargs = cfp->_nparameters;
            child.is_tailcall = false;
            child.known_this_cls = cls;
            child.known_this_inst = inst_p;
            child.known_this_vinst = vi;
            child.alias_parent_slot.assign(cfp->_stacksize, -1);
            child.dirty_boxed.assign(cfp->_stacksize, false);
            child.dirty_rc.assign(cfp->_stacksize, false);
            child.vinst.assign(cfp->_stacksize, nullptr);
            child.known_inst_cls.assign(cfp->_stacksize, nullptr);
            child.known_inst_ptr.assign(cfp->_stacksize, nullptr);
            child.ret_bb = LLVMAppendBasicBlockInContext(c, fn, ("icret_" + std::to_string(depth + 1) + "_" + std::to_string(ip)).c_str());
            child.ret_uval = nullptr;
            child.ret_box_dst = nullptr;

            child.uval.assign(cfp->_stacksize, nullptr);
            for(SQInteger r = 0; r < cfp->_stacksize; ++r) {
                if(child.plan.ever_unboxed[r]) {
                    child.uval[r] = make_alloca(word, ("icu_" + std::to_string(depth + 1) + "_" + std::to_string(r)).c_str());
                }
            }

            // Transfer parameters (actual args + default params); param 0 is known_this_inst / known_this_vinst!
            bool straight_line = plan_is_straight_line(child.plan);
            for(SQInteger a = 1; a < i._arg3; ++a) {
                SQInteger parent_r = i._arg2 + a;
                FlowType cft = child.plan.in_ft[0][a];
                FlowType pft = F.plan.in_ft[ip][parent_r];
                if(is_unboxed(cft)) {
                    LLVMBuildStore(b, pre_unboxed[a] ? pre_unboxed[a] : load_u(parent_r), child.uval[a]);
                } else if(parent_r >= 0 && parent_r < (SQInteger)F.vinst.size() && F.vinst[parent_r]) {
                    if((straight_line || param_never_escapes_in_plan(child.plan, a)) && !child.plan.captured[a]) {
                        child.vinst[a] = F.vinst[parent_r];
                    } else {
                        materialize_vinst(F, F.vinst[parent_r]);
                        if(!child.plan.param_written[a] && !child.plan.captured[a]) {
                            child.alias_parent_slot[a] = parent_r;
                        } else {
                            copy_slot_fast(raw_slot_ptr(child.slot_offset + a), slot_ptr(F, parent_r));
                            child.dirty_boxed[a] = true;
                            child.dirty_rc[a] = true;
                        }
                    }
                } else {
                    if(!child.plan.param_written[a] && !child.plan.captured[a] && !is_unboxed(pft)) {
                        child.alias_parent_slot[a] = parent_r;
                    } else {
                        if(is_unboxed(pft)) {
                            store_scalar_slot_fast(raw_slot_ptr(child.slot_offset + a), sq_type_of_ft(pft), load_u(parent_r));
                        } else {
                            copy_slot_fast(raw_slot_ptr(child.slot_offset + a), slot_ptr(F, parent_r));
                        }
                        child.dirty_boxed[a] = true;
                        child.dirty_rc[a] = true;
                    }
                }
            }
            for(SQInteger a = i._arg3; a < cfp->_nparameters; ++a) {
                const SQObjectPtr &def = ctor->_defaultparams[a - first_def];
                FlowType cft = child.plan.in_ft[0][a];
                if(is_unboxed(cft)) {
                    SQInteger bits = 0;
                    std::memcpy(&bits, &def._unVal, sizeof(bits));
                    LLVMBuildStore(b, integer(bits), child.uval[a]);
                } else if(sq_type(def) != OT_NULL || !arg_nulls[a]) {
                    copy_slot_fast(raw_slot_ptr(child.slot_offset + a), ptr_const((uintptr_t)&ctor->_defaultparams[a - first_def]));
                    child.dirty_boxed[a] = true;
                    child.dirty_rc[a] = true;
                }
            }
            for(SQInteger r = cfp->_nparameters; r < cfp->_stacksize; ++r) {
                if(child.uval[r]) LLVMBuildStore(b, integer(0), child.uval[r]);
            }

            SQInteger reach_insns = 0;
            for(SQInteger cip = 0; cip < cfp->_ninstructions; ++cip) if(child.plan.reachable[cip]) reach_insns++;
            total_inlined_insns += reach_insns;
            active_protos.push_back(cfp);
            bool ok = emit_frame_body_inner(child, depth + 1);
            active_protos.pop_back();
            if(!ok) return false;

            LLVMPositionBuilderAtEnd(b, child.ret_bb);
            if(vi != nullptr) {
                if(i.op == _OP_TAILCALL) {
                    cleanup_dirty_boxed(F);
                    LLVMBuildBr(b, F.ret_bb);
                    is_tail_terminated = true;
                    return true;
                }
                if(i._arg0 != 255) {
                    set_vinst(F, i._arg0, vi);
                }
                is_tail_terminated = false;
                return true;
            }
            // Heap-allocated constructor finished! Store inst_p (with +1 ref) to result destination.
            auto store_new_inst = [&](LLVMValueRef dst_sp) {
                null_slot_fast(dst_sp);
                auto ref_p = byte_gep(inst_p, (SQInteger)offsetof(SQRefCounted, _uiRef), "cirp");
                auto ref_v = LLVMBuildLoad2(b, word, ref_p, "cirv");
                LLVMBuildStore(b, LLVMBuildAdd(b, ref_v, integer(1), "cirv1"), ref_p);
                LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_INSTANCE, false), slot_type_ptr(dst_sp));
                LLVMBuildStore(b, inst_p, slot_val_ptr(dst_sp));
            };
            if(i.op == _OP_TAILCALL) {
                if(F.parent == nullptr) {
                    store_new_inst(out_p);
                    cleanup_dirty_boxed(F);
                    LLVMBuildRet(b, integer(SQ_JIT_NATIVE_RETURNED));
                } else {
                    if(F.ret_box_dst) {
                        store_new_inst(F.ret_box_dst);
                    } else {
                        helper_call((uintptr_t)&gen_release_ref, void_ty, {inst_p});
                    }
                    cleanup_dirty_boxed(F);
                    LLVMBuildBr(b, F.ret_bb);
                }
                is_tail_terminated = true;
                return true;
            }
            if(i._arg0 != 255) {
                clear_vinst(F, i._arg0);
                mark_dirty(F, i._arg0);
                store_new_inst(slot_ptr(F, i._arg0));
                set_known_inst(F, i._arg0, cls, inst_p);
            } else {
                helper_call((uintptr_t)&gen_release_ref, void_ty, {inst_p});
            }
            is_tail_terminated = false;
            return true;
        };

        // Main instruction lowering loop!
        for(SQInteger ip = 0; ip < N; ++ip) {
            LLVMPositionBuilderAtEnd(b, blocks[ip]);
            if(!F.plan.reachable[ip]) {
                LLVMBuildUnreachable(b);
                continue;
            }
            if(ip > 0) {
                if(F.plan.pred_count[ip] <= 1 && !F.block_in_vinst[ip].empty()) {
                    F.vinst = F.block_in_vinst[ip];
                    F.known_inst_cls = F.block_in_kcls[ip];
                    F.known_inst_ptr = F.block_in_kptr[ip];
                    epoch_dirty = F.block_in_ep_dirty[ip];
                } else if(F.plan.pred_count[ip] > 1 || F.plan.analysis.leaders[ip]) {
                    if(!F.join_vinst[ip].empty()) F.vinst = F.join_vinst[ip];
                    else F.vinst.assign(S, nullptr);
                    F.known_inst_cls.assign(S, nullptr);
                    F.known_inst_ptr.assign(S, nullptr);
                    if(F.plan.pred_count[ip] > 1) epoch_dirty = false;
                }
            }
            const auto &i = p->_instructions[ip];
            if(F.plan.skip_prep[ip] || F.plan.skip_key_load[ip]) {
                emit_edge_br(F, F.plan.out_ft[ip], ip + 1, blocks);
                continue;
            }
            bool terminal = false;

            switch(i.op) {
            case _OP_LINE: break;
            case _OP_LOADINT:
                emit_store_scalar(ip, i._arg0, OT_INTEGER, integer((SQInteger)(SQInt32)i._arg1));
                break;
            case _OP_LOADBOOL:
                emit_store_scalar(ip, i._arg0, OT_BOOL, integer(i._arg1 ? 1 : 0));
                break;
            case _OP_LOADFLOAT: {
                SQFloat fval = 0;
                std::memcpy(&fval, &i._arg1, sizeof(fval));
                SQInteger bits = 0;
                std::memcpy(&bits, &fval, sizeof(bits));
                emit_store_scalar(ip, i._arg0, OT_FLOAT, integer(bits));
                break;
            }
            case _OP_LOAD:
                if(is_unboxed(F.plan.out_ft[ip][i._arg0])) {
                    store_u_at(ip, i._arg0, lit_bits(i._arg1));
                } else {
                    clear_vinst(F, i._arg0);
                    mark_dirty(F, i._arg0);
                    copy_slot_fast(slot_ptr(F, i._arg0), ptr_const((uintptr_t)&p->_literals[i._arg1]));
                }
                break;
            case _OP_DLOAD:
                if(is_unboxed(F.plan.out_ft[ip][i._arg0])) store_u_at(ip, i._arg0, lit_bits(i._arg1));
                else { clear_vinst(F, i._arg0); mark_dirty(F, i._arg0); copy_slot_fast(slot_ptr(F, i._arg0), ptr_const((uintptr_t)&p->_literals[i._arg1])); }
                if(is_unboxed(F.plan.out_ft[ip][i._arg2])) store_u_at(ip, i._arg2, lit_bits(i._arg3));
                else { clear_vinst(F, i._arg2); mark_dirty(F, i._arg2); copy_slot_fast(slot_ptr(F, i._arg2), ptr_const((uintptr_t)&p->_literals[i._arg3])); }
                break;
            case _OP_LOADNULLS:
                for(SQInteger n = 0; n < i._arg1; ++n) {
                    if(F.vinst[i._arg0 + n]) {
                        F.vinst[i._arg0 + n] = nullptr;
                    } else {
                        mark_dirty(F, i._arg0 + n);
                        null_slot_fast(slot_ptr(F, i._arg0 + n));
                    }
                }
                break;
            case _OP_LOADROOT:
                clear_vinst(F, i._arg0);
                mark_dirty(F, i._arg0);
                helper_call((uintptr_t)&gen_load_root, void_ty, {vm_p, slot_ptr(F, i._arg0)});
                break;
            case _OP_GETBASE:
                clear_vinst(F, i._arg0);
                mark_dirty(F, i._arg0);
                helper_call((uintptr_t)&gen_get_base, void_ty, {F.clo_v, slot_ptr(F, i._arg0)});
                break;
            case _OP_MOVE: {
                if(i._arg0 == i._arg1) break;
                FlowType sf = F.plan.in_ft[ip][i._arg1], df = F.plan.out_ft[ip][i._arg0];
                if(!is_unboxed(df) && !is_unboxed(sf) && F.vinst[i._arg1]) {
                    set_vinst(F, i._arg0, F.vinst[i._arg1]);
                } else if(is_unboxed(df) && is_unboxed(sf)) store_u_at(ip, i._arg0, load_u(i._arg1));
                else if(is_unboxed(df)) {
                    auto sp = slot_ptr(F, i._arg1);
                    guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(sp), "mt"),
                                                 LLVMConstInt(tag_ty, sq_type_of_ft(df), false), "mtok"), ip);
                    store_u_at(ip, i._arg0, LLVMBuildLoad2(b, word, slot_val_ptr(sp), "mv"));
                } else if(is_unboxed(sf)) {
                    clear_vinst(F, i._arg0);
                    mark_dirty(F, i._arg0);
                    store_scalar_slot_fast(slot_ptr(F, i._arg0), sq_type_of_ft(sf), load_u(i._arg1));
                } else {
                    SQClass *skcls = F.known_inst_cls[i._arg1];
                    LLVMValueRef skptr = F.known_inst_ptr[i._arg1];
                    clear_vinst(F, i._arg0);
                    mark_dirty(F, i._arg0);
                    copy_slot_fast(slot_ptr(F, i._arg0), slot_ptr(F, i._arg1));
                    if(skcls) set_known_inst(F, i._arg0, skcls, skptr);
                }
                break;
            }
            case _OP_DMOVE: {
                auto do_m = [&](SQInteger d, SQInteger s, FlowType sf, FlowType df, bool check_rel) {
                    if(d == s) return;
                    if(!is_unboxed(df) && !is_unboxed(sf) && F.vinst[s]) {
                        set_vinst(F, d, F.vinst[s]);
                    } else if(is_unboxed(df) && is_unboxed(sf)) {
                        if(check_rel) store_u_at(ip, d, load_u(s));
                        else { clear_vinst(F, d); store_u(d, load_u(s)); }
                    } else if(is_unboxed(df)) {
                        auto sp = slot_ptr(F, s);
                        guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(sp), "mt"),
                                                     LLVMConstInt(tag_ty, sq_type_of_ft(df), false), "mtok"), ip);
                        auto mv = LLVMBuildLoad2(b, word, slot_val_ptr(sp), "mv");
                        if(check_rel) store_u_at(ip, d, mv);
                        else { clear_vinst(F, d); store_u(d, mv); }
                    } else if(is_unboxed(sf)) {
                        clear_vinst(F, d);
                        mark_dirty(F, d);
                        store_scalar_slot_fast(slot_ptr(F, d), sq_type_of_ft(sf), load_u(s));
                    } else {
                        clear_vinst(F, d);
                        mark_dirty(F, d);
                        copy_slot_fast(slot_ptr(F, d), slot_ptr(F, s));
                    }
                };
                if(i._arg0 == i._arg2 && i._arg3 != i._arg0) {
                    do_m(i._arg2, i._arg3, F.plan.in_ft[ip][i._arg3], F.plan.out_ft[ip][i._arg2], true);
                } else {
                    FlowType sf1 = F.plan.in_ft[ip][i._arg1], df1 = F.plan.out_ft[ip][i._arg0];
                    do_m(i._arg0, i._arg1, sf1, df1, true);
                    FlowType sf2 = (i._arg3 == i._arg0) ? df1 : F.plan.in_ft[ip][i._arg3];
                    FlowType df2 = F.plan.out_ft[ip][i._arg2];
                    do_m(i._arg2, i._arg3, sf2, df2, i._arg2 != i._arg0);
                }
                break;
            }
            case _OP_INCL: case _OP_PINCL: {
                if(F.plan.in_ft[ip][i._arg1] == FT_INT) {
                    auto old = load_u(i._arg1);
                    auto nv = LLVMBuildAdd(b, old, integer((signed char)i._arg3), "inc");
                    store_u(i._arg1, nv);
                    if(i._arg0 != 255) emit_store_scalar(ip, i._arg0, OT_INTEGER, i.op == _OP_PINCL ? old : nv);
                } else {
                    auto sp = slot_ptr(F, i._arg1);
                    guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(sp), "it"),
                                                 LLVMConstInt(tag_ty, OT_INTEGER, false), "iok"), ip);
                    auto old = LLVMBuildLoad2(b, word, slot_val_ptr(sp), "old");
                    auto nv = LLVMBuildAdd(b, old, integer((signed char)i._arg3), "inc");
                    LLVMBuildStore(b, nv, slot_val_ptr(sp));
                    if(i._arg0 != 255) emit_store_scalar(ip, i._arg0, OT_INTEGER, i.op == _OP_PINCL ? old : nv);
                }
                break;
            }
            case _OP_NEG: {
                FlowType sf = F.plan.in_ft[ip][i._arg1];
                if(sf == FT_INT) emit_store_scalar(ip, i._arg0, OT_INTEGER, LLVMBuildNeg(b, load_u(i._arg1), "neg"));
                else if(sf == FT_FLOAT) {
                    auto fv = LLVMBuildFNeg(b, LLVMBuildBitCast(b, load_u(i._arg1), real, "fn"), "fneg");
                    emit_store_scalar(ip, i._arg0, OT_FLOAT, LLVMBuildBitCast(b, fv, word, "fnb"));
                } else {
                    materialize_slot(F, i._arg1, sf);
                    clear_vinst(F, i._arg0);
                    auto ok = helper_call((uintptr_t)&gen_neg_slow, word, {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(i._arg0), integer(i._arg1)});
                    reload_svals();
                    check_err(ok);
                    mark_dirty(F, i._arg0);
                    if(is_unboxed(F.plan.out_ft[ip][i._arg0])) {
                        auto sp = slot_ptr(F, i._arg0);
                        guard_post_unbox(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(sp), "nt"),
                                                          LLVMConstInt(tag_ty, sq_type_of_ft(F.plan.out_ft[ip][i._arg0]), false), "ntok"), ip, i._arg0);
                        store_u(i._arg0, LLVMBuildLoad2(b, word, slot_val_ptr(sp), "nv"));
                    }
                }
                break;
            }
            case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD: {
                FlowType lt = F.plan.in_ft[ip][i._arg2], rt = F.plan.in_ft[ip][i._arg1], outt = F.plan.out_ft[ip][i._arg0];
                if(lt == FT_INT && rt == FT_INT) {
                    auto lv = load_u(i._arg2), rv = load_u(i._arg1);
                    LLVMValueRef res;
                    if(i.op == _OP_ADD) res = LLVMBuildAdd(b, lv, rv, "add");
                    else if(i.op == _OP_SUB) res = LLVMBuildSub(b, lv, rv, "sub");
                    else if(i.op == _OP_MUL) res = LLVMBuildMul(b, lv, rv, "mul");
                    else {
                        guard_deopt(F, LLVMBuildICmp(b, LLVMIntNE, rv, integer(0), "nz"), ip);
                        auto ovf = LLVMBuildAnd(b, LLVMBuildICmp(b, LLVMIntEQ, lv, integer(INT64_MIN), "min"),
                                                LLVMBuildICmp(b, LLVMIntEQ, rv, integer(-1), "m1"), "ovf");
                        guard_deopt(F, LLVMBuildNot(b, ovf, "noovf"), ip);
                        res = (i.op == _OP_DIV) ? LLVMBuildSDiv(b, lv, rv, "sdiv") : LLVMBuildSRem(b, lv, rv, "srem");
                    }
                    emit_store_scalar(ip, i._arg0, OT_INTEGER, res);
                } else if((lt == FT_FLOAT || lt == FT_INT) && (rt == FT_FLOAT || rt == FT_INT) && i.op != _OP_MOD) {
                    auto lv = load_u(i._arg2), rv = load_u(i._arg1);
                    auto fl = (lt == FT_FLOAT) ? LLVMBuildBitCast(b, lv, real, "fl") : LLVMBuildSIToFP(b, lv, real, "cl");
                    auto fr = (rt == FT_FLOAT) ? LLVMBuildBitCast(b, rv, real, "fr") : LLVMBuildSIToFP(b, rv, real, "cr");
                    LLVMValueRef res = (i.op == _OP_ADD) ? LLVMBuildFAdd(b, fl, fr, "fadd")
                                     : (i.op == _OP_SUB) ? LLVMBuildFSub(b, fl, fr, "fsub")
                                     : (i.op == _OP_MUL) ? LLVMBuildFMul(b, fl, fr, "fmul")
                                                         : LLVMBuildFDiv(b, fl, fr, "fdiv");
                    emit_store_scalar(ip, i._arg0, OT_FLOAT, LLVMBuildBitCast(b, res, word, "fb"));
                } else if(outt == FT_INT) {
                    auto get_i = [&](SQInteger reg, FlowType ft) -> LLVMValueRef {
                        if(ft == FT_INT) return load_u(reg);
                        auto sp = slot_ptr(F, reg);
                        guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(sp), "it"),
                                                     LLVMConstInt(tag_ty, OT_INTEGER, false), "ii"), ip);
                        return LLVMBuildLoad2(b, word, slot_val_ptr(sp), "iv");
                    };
                    auto lv = get_i(i._arg2, lt), rv = get_i(i._arg1, rt);
                    LLVMValueRef res;
                    if(i.op == _OP_ADD) res = LLVMBuildAdd(b, lv, rv, "add");
                    else if(i.op == _OP_SUB) res = LLVMBuildSub(b, lv, rv, "sub");
                    else if(i.op == _OP_MUL) res = LLVMBuildMul(b, lv, rv, "mul");
                    else {
                        guard_deopt(F, LLVMBuildICmp(b, LLVMIntNE, rv, integer(0), "nz"), ip);
                        auto ovf = LLVMBuildAnd(b, LLVMBuildICmp(b, LLVMIntEQ, lv, integer(INT64_MIN), "min"),
                                                LLVMBuildICmp(b, LLVMIntEQ, rv, integer(-1), "m1"), "ovf");
                        guard_deopt(F, LLVMBuildNot(b, ovf, "noovf"), ip);
                        res = (i.op == _OP_DIV) ? LLVMBuildSDiv(b, lv, rv, "sdiv") : LLVMBuildSRem(b, lv, rv, "srem");
                    }
                    store_u(i._arg0, res);
                } else if(outt == FT_FLOAT && i.op != _OP_MOD) {
                    auto get_f = [&](SQInteger reg, FlowType ft, LLVMValueRef &is_f_out) -> LLVMValueRef {
                        if(ft == FT_FLOAT) {
                            is_f_out = LLVMConstInt(LLVMInt1TypeInContext(c), 1, false);
                            return LLVMBuildBitCast(b, load_u(reg), real, "fl");
                        }
                        if(ft == FT_INT) {
                            is_f_out = LLVMConstInt(LLVMInt1TypeInContext(c), 0, false);
                            return LLVMBuildSIToFP(b, load_u(reg), real, "cl");
                        }
                        auto sp = slot_ptr(F, reg);
                        auto t = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(sp), "nt");
                        auto v = LLVMBuildLoad2(b, word, slot_val_ptr(sp), "nv");
                        auto is_f = LLVMBuildICmp(b, LLVMIntEQ, t, LLVMConstInt(tag_ty, OT_FLOAT, false), "isf");
                        auto is_i = LLVMBuildICmp(b, LLVMIntEQ, t, LLVMConstInt(tag_ty, OT_INTEGER, false), "isi");
                        guard_deopt(F, LLVMBuildOr(b, is_f, is_i, "isn"), ip);
                        is_f_out = is_f;
                        return LLVMBuildSelect(b, is_f, LLVMBuildBitCast(b, v, real, "fv"), LLVMBuildSIToFP(b, v, real, "iv"), "nf");
                    };
                    LLVMValueRef l_is_f = nullptr, r_is_f = nullptr;
                    auto fl = get_f(i._arg2, lt, l_is_f), fr = get_f(i._arg1, rt, r_is_f);
                    // Soundness: if both operands are OT_INTEGER at runtime, Squirrel performs exact
                    // 64-bit integer arithmetic (preserving integer type and >53-bit precision).
                    if(lt != FT_FLOAT && rt != FT_FLOAT) {
                        guard_deopt(F, LLVMBuildOr(b, l_is_f, r_is_f, "anyf"), ip);
                    }
                    LLVMValueRef res = (i.op == _OP_ADD) ? LLVMBuildFAdd(b, fl, fr, "fadd")
                                     : (i.op == _OP_SUB) ? LLVMBuildFSub(b, fl, fr, "fsub")
                                     : (i.op == _OP_MUL) ? LLVMBuildFMul(b, fl, fr, "fmul")
                                                         : LLVMBuildFDiv(b, fl, fr, "fdiv");
                    store_u(i._arg0, LLVMBuildBitCast(b, res, word, "fb"));
                } else if(F.plan.arith_mm[ip].cls != nullptr && !is_unboxed(lt)) {
                    SQClass *cls = F.plan.arith_mm[ip].cls;
                    SQClosure *mm = F.plan.arith_mm[ip].mm;
                    emit_epoch_check(F, ip, true);
                    VInst *lvi = (i._arg2 >= 0 && i._arg2 < (SQInteger)F.vinst.size()) ? F.vinst[i._arg2] : nullptr;
                    SQInteger mm_regs[2] = { (SQInteger)i._arg2, (SQInteger)i._arg1 };
                    bool mm_tail = false;
                    if(lvi != nullptr && lvi->cls == cls &&
                       try_emit_inline(ip, i, mm->_function, ptr_const((uintptr_t)mm), mm, -1, ip, mm_tail, mm_regs, 2, true)) {
                        // Inlined operator metamethod directly on virtual lhs (zero heap alloc, zero class guard)!
                        break;
                    }
                    auto lsp = slot_ptr(F, i._arg2);
                    if(i._arg2 < (SQInteger)F.known_inst_cls.size() && F.known_inst_cls[i._arg2] == cls) {
                        // Already guarded OT_INSTANCE of cls!
                    } else {
                        guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(lsp), "amt"),
                                                     LLVMConstInt(tag_ty, OT_INSTANCE, false), "amis"), ip);
                        auto inst_p = LLVMBuildLoad2(b, pointer, slot_val_ptr(lsp), "ami");
                        auto cls_p = LLVMBuildLoad2(b, pointer, byte_gep(inst_p, (SQInteger)offsetof(SQInstance, _class), "amcp"), "amcls");
                        guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, cls_p, ptr_const((uintptr_t)cls), "amcm"), ip);
                        set_known_inst(F, i._arg2, cls, inst_p);
                    }

                    if(try_emit_inline(ip, i, mm->_function, ptr_const((uintptr_t)mm), mm, -1, ip, mm_tail, mm_regs, 2, true)) {
                        // Inlined operator metamethod (e.g. Vector._add -> Vector.add -> Vector.constructor)!
                    } else if(F.parent == nullptr) {
                        SQInteger tmp_off = F.slot_offset + S;
                        if(tmp_off + 2 > max_needed_slots) max_needed_slots = tmp_off + 2;
                        auto a0_sp = raw_slot_ptr(tmp_off);
                        auto a1_sp = raw_slot_ptr(tmp_off + 1);
                        copy_slot_fast(a0_sp, lsp);
                        if(is_unboxed(rt)) {
                            store_scalar_slot_fast(a1_sp, sq_type_of_ft(rt), load_u(i._arg1));
                        } else {
                            copy_slot_fast(a1_sp, slot_ptr(F, i._arg1));
                        }
                        auto newbase = LLVMBuildAdd(b, frame_sbase_i64(F), integer(S), "amnb");
                        LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_NULL, false), slot_type_ptr(call_res_alloca));
                        LLVMBuildStore(b, integer(0), slot_val_ptr(call_res_alloca));
                        emit_fast_direct_call(F, ip, ptr_const((uintptr_t)mm), newbase, 2, true, mm->_function);
                        null_slot_fast(raw_slot_ptr(tmp_off));
                        null_slot_fast(raw_slot_ptr(tmp_off + 1));
                        clear_vinst(F, i._arg0);
                        mark_dirty(F, i._arg0);
                        copy_slot_fast(slot_ptr(F, i._arg0), call_res_alloca);
                        null_slot_fast(call_res_alloca);
                        SQInteger next_ip = ip + 1 < N ? ip + 1 : ip;
                        emit_epoch_check(F, next_ip);
                    } else {
                        // Inside an inlined frame and mm didn't inline: use gen_arith_slow (safe above vm->_top!).
                        materialize_slot(F, i._arg2, lt);
                        materialize_slot(F, i._arg1, rt);
                        clear_vinst(F, i._arg0);
                        SQInteger opch = i.op == _OP_ADD ? '+' : i.op == _OP_SUB ? '-' : i.op == _OP_MUL ? '*' : i.op == _OP_DIV ? '/' : '%';
                        check_err(helper_call((uintptr_t)&gen_arith_slow, word,
                                              {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(opch),
                                               integer(i._arg0), integer(i._arg2), integer(i._arg1)}));
                        reload_svals();
                        epoch_dirty = true;
                        mark_dirty(F, i._arg0);
                    }
                } else {
                    auto slow_bb = LLVMAppendBasicBlockInContext(c, fn, "aslow");
                    auto done_bb = LLVMAppendBasicBlockInContext(c, fn, "adone");
                    if(i.op == _OP_ADD || i.op == _OP_SUB || i.op == _OP_MUL) {
                        auto get_tv = [&](SQInteger reg, FlowType ft, LLVMValueRef &to, LLVMValueRef &vo) {
                            if(is_unboxed(ft)) { to = LLVMConstInt(tag_ty, sq_type_of_ft(ft), false); vo = load_u(reg); }
                            else { auto sp = slot_ptr(F, reg); to = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(sp), "at"); vo = LLVMBuildLoad2(b, word, slot_val_ptr(sp), "av"); }
                        };
                        LLVMValueRef ltag, lval, rtag, rval;
                        get_tv(i._arg2, lt, ltag, lval);
                        get_tv(i._arg1, rt, rtag, rval);
                        auto bi = LLVMBuildAnd(b, LLVMBuildICmp(b, LLVMIntEQ, ltag, LLVMConstInt(tag_ty, OT_INTEGER, false), "li"),
                                               LLVMBuildICmp(b, LLVMIntEQ, rtag, LLVMConstInt(tag_ty, OT_INTEGER, false), "ri"), "bi");
                        auto fi_bb = LLVMAppendBasicBlockInContext(c, fn, "afi");
                        auto cf_bb = LLVMAppendBasicBlockInContext(c, fn, "acf");
                        auto ff_bb = LLVMAppendBasicBlockInContext(c, fn, "aff");
                        LLVMBuildCondBr(b, bi, fi_bb, cf_bb);
                        LLVMPositionBuilderAtEnd(b, fi_bb);
                        LLVMValueRef ires = (i.op == _OP_ADD) ? LLVMBuildAdd(b, lval, rval, "ia")
                                          : (i.op == _OP_SUB) ? LLVMBuildSub(b, lval, rval, "is")
                                                              : LLVMBuildMul(b, lval, rval, "im");
                        mark_dirty(F, i._arg0);
                        store_scalar_slot_fast(slot_ptr(F, i._arg0), OT_INTEGER, ires);
                        LLVMBuildBr(b, done_bb);

                        LLVMPositionBuilderAtEnd(b, cf_bb);
                        auto bf = LLVMBuildAnd(b, LLVMBuildICmp(b, LLVMIntEQ, ltag, LLVMConstInt(tag_ty, OT_FLOAT, false), "lf"),
                                               LLVMBuildICmp(b, LLVMIntEQ, rtag, LLVMConstInt(tag_ty, OT_FLOAT, false), "rf"), "bf");
                        LLVMBuildCondBr(b, bf, ff_bb, slow_bb);
                        LLVMPositionBuilderAtEnd(b, ff_bb);
                        auto fl = LLVMBuildBitCast(b, lval, real, "fl"), fr = LLVMBuildBitCast(b, rval, real, "fr");
                        LLVMValueRef fres = (i.op == _OP_ADD) ? LLVMBuildFAdd(b, fl, fr, "fa")
                                          : (i.op == _OP_SUB) ? LLVMBuildFSub(b, fl, fr, "fs")
                                                              : LLVMBuildFMul(b, fl, fr, "fm");
                        mark_dirty(F, i._arg0);
                        store_scalar_slot_fast(slot_ptr(F, i._arg0), OT_FLOAT, LLVMBuildBitCast(b, fres, word, "fb"));
                        LLVMBuildBr(b, done_bb);
                    } else {
                        LLVMBuildBr(b, slow_bb);
                    }
                    LLVMPositionBuilderAtEnd(b, slow_bb);
                    materialize_slot(F, i._arg2, lt);
                    if(i._arg1 != i._arg2) materialize_slot(F, i._arg1, rt);
                    SQInteger opch = i.op == _OP_ADD ? '+' : i.op == _OP_SUB ? '-' : i.op == _OP_MUL ? '*' : i.op == _OP_DIV ? '/' : '%';
                    auto ok = helper_call((uintptr_t)&gen_arith_slow, word,
                                          {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(opch),
                                           integer(i._arg0), integer(i._arg2), integer(i._arg1)});
                    reload_svals();
                    check_err(ok);
                    mark_dirty(F, i._arg0);
                    LLVMBuildBr(b, done_bb);
                    LLVMPositionBuilderAtEnd(b, done_bb);
                }
                break;
            }
            case _OP_BITW: {
                FlowType lt = F.plan.in_ft[ip][i._arg2], rt = F.plan.in_ft[ip][i._arg1];
                auto get_i = [&](SQInteger reg, FlowType ft) -> LLVMValueRef {
                    if(ft == FT_INT) return load_u(reg);
                    auto sp = slot_ptr(F, reg);
                    guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(sp), "bt"),
                                                 LLVMConstInt(tag_ty, OT_INTEGER, false), "bi"), ip);
                    return LLVMBuildLoad2(b, word, slot_val_ptr(sp), "bv");
                };
                auto lv = get_i(i._arg2, lt), rv = get_i(i._arg1, rt);
                LLVMValueRef res;
                if(i._arg3 == BW_AND) res = LLVMBuildAnd(b, lv, rv, "band");
                else if(i._arg3 == BW_OR) res = LLVMBuildOr(b, lv, rv, "bor");
                else if(i._arg3 == BW_XOR) res = LLVMBuildXor(b, lv, rv, "bxor");
                else {
                    rv = LLVMBuildAnd(b, rv, integer(63), "shift_count");
                    if(i._arg3 == BW_SHIFTL) res = LLVMBuildShl(b, lv, rv, "shl");
                    else if(i._arg3 == BW_SHIFTR) res = LLVMBuildAShr(b, lv, rv, "ashr");
                    else res = LLVMBuildLShr(b, lv, rv, "lshr");
                }
                emit_store_scalar(ip, i._arg0, OT_INTEGER, res);
                break;
            }
            case _OP_BWNOT: {
                LLVMValueRef v;
                if(F.plan.in_ft[ip][i._arg1] == FT_INT) v = load_u(i._arg1);
                else {
                    auto sp = slot_ptr(F, i._arg1);
                    guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(sp), "bt"),
                                                 LLVMConstInt(tag_ty, OT_INTEGER, false), "bi"), ip);
                    v = LLVMBuildLoad2(b, word, slot_val_ptr(sp), "bv");
                }
                emit_store_scalar(ip, i._arg0, OT_INTEGER, LLVMBuildNot(b, v, "bwnot"));
                break;
            }
            case _OP_NOT: {
                FlowType sf = F.plan.in_ft[ip][i._arg1];
                LLVMValueRef falsy;
                if(sf == FT_INT || sf == FT_BOOL) falsy = LLVMBuildICmp(b, LLVMIntEQ, load_u(i._arg1), integer(0), "iz");
                else if(sf == FT_FLOAT) falsy = LLVMBuildFCmp(b, LLVMRealOEQ, LLVMBuildBitCast(b, load_u(i._arg1), real, "fv"), LLVMConstReal(real, 0.0), "fz");
                else falsy = LLVMBuildICmp(b, LLVMIntEQ, helper_call((uintptr_t)&gen_is_truthy, word, {slot_ptr(F, i._arg1)}), integer(0), "bf");
                emit_store_scalar(ip, i._arg0, OT_BOOL, LLVMBuildZExt(b, falsy, word, "notb"));
                break;
            }
            case _OP_EQ: case _OP_NE: {
                bool is_ne = (i.op == _OP_NE);
                if(ip + 1 < N && F.plan.const_jz[ip + 1] != 0 &&
                   !F.plan.analysis.live_in[ip + 1].test(i._arg0)) {
                    break;
                }
                if(ip + 1 < N && F.plan.const_jz[ip + 1] != 0) {
                    emit_store_scalar(ip, i._arg0, OT_BOOL, integer(F.plan.const_jz[ip + 1] == 1 ? 1 : 0));
                    break;
                }
                if(F.plan.typeof_eq[ip].src_reg >= 0) {
                    SQInteger sreg = F.plan.typeof_eq[ip].src_reg;
                    SQObjectType eot = F.plan.typeof_eq[ip].expected_ot;
                    FlowType sf = F.plan.in_ft[ip][sreg];
                    if(is_unboxed(sf)) {
                        bool matched = (sq_type_of_ft(sf) == eot);
                        emit_store_scalar(ip, i._arg0, OT_BOOL, integer(is_ne ? !matched : matched));
                    } else {
                        auto sp = slot_ptr(F, sreg);
                        auto t = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(sp), "tot");
                        auto may_mm = LLVMBuildOr(b,
                            LLVMBuildICmp(b, LLVMIntEQ, t, LLVMConstInt(tag_ty, OT_INSTANCE, false), "toi"),
                            LLVMBuildICmp(b, LLVMIntEQ, t, LLVMConstInt(tag_ty, OT_USERDATA, false), "tou"), "tomm");
                        auto fast_bb = LLVMAppendBasicBlockInContext(c, fn, "toqf");
                        auto slow_bb = LLVMAppendBasicBlockInContext(c, fn, "toqs");
                        auto done_bb = LLVMAppendBasicBlockInContext(c, fn, "toqd");
                        LLVMBuildCondBr(b, may_mm, slow_bb, fast_bb);
                        LLVMPositionBuilderAtEnd(b, fast_bb);
                        auto eq = LLVMBuildICmp(b, is_ne ? LLVMIntNE : LLVMIntEQ, t, LLVMConstInt(tag_ty, eot, false), "toeq");
                        LLVMBuildStore(b, LLVMBuildZExt(b, eq, word, "toeqw"), tmp_bool);
                        LLVMBuildBr(b, done_bb);
                        LLVMPositionBuilderAtEnd(b, slow_bb);
                        SQInteger tip = F.plan.typeof_eq[ip].typeof_ip;
                        SQInteger treg = p->_instructions[tip]._arg0;
                        check_err(helper_call((uintptr_t)&gen_typeof, word,
                                              {vm_p, F.clo_v, frame_sbase_i64(F), integer(tip), integer(treg), integer(sreg)}));
                        reload_svals();
                        mark_dirty(F, treg);
                        auto eqv = helper_call((uintptr_t)&gen_eq_slow, word,
                                               {vm_p, slot_ptr(F, treg), ptr_const((uintptr_t)&p->_literals[i._arg1])});
                        LLVMBuildStore(b, is_ne ? LLVMBuildXor(b, eqv, integer(1), "tone") : eqv, tmp_bool);
                        LLVMBuildBr(b, done_bb);
                        LLVMPositionBuilderAtEnd(b, done_bb);
                        emit_store_scalar(ip, i._arg0, OT_BOOL, LLVMBuildLoad2(b, word, tmp_bool, "tores"));
                    }
                    break;
                }
                FlowType lr = F.plan.in_ft[ip][i._arg2];
                FlowType rr = i._arg3 ? ft_of_mask(sqjit_type_mask_of(sq_type(p->_literals[i._arg1]))) : F.plan.in_ft[ip][i._arg1];
                bool rhs_null = i._arg3 && sq_type(p->_literals[i._arg1]) == OT_NULL;
                if(lr == FT_INT && rr == FT_INT) {
                    auto rv = i._arg3 ? lit_bits(i._arg1) : load_u(i._arg1);
                    auto eq = LLVMBuildICmp(b, is_ne ? LLVMIntNE : LLVMIntEQ, load_u(i._arg2), rv, "eq");
                    emit_store_scalar(ip, i._arg0, OT_BOOL, LLVMBuildZExt(b, eq, word, "eqb"));
                } else if((lr == FT_FLOAT || lr == FT_INT) && (rr == FT_FLOAT || rr == FT_INT)) {
                    auto lv = load_u(i._arg2), rv = i._arg3 ? lit_bits(i._arg1) : load_u(i._arg1);
                    auto fl = (lr == FT_FLOAT) ? LLVMBuildBitCast(b, lv, real, "fl") : LLVMBuildSIToFP(b, lv, real, "cl");
                    auto fr = (rr == FT_FLOAT) ? LLVMBuildBitCast(b, rv, real, "fr") : LLVMBuildSIToFP(b, rv, real, "cr");
                    auto eq = LLVMBuildFCmp(b, is_ne ? LLVMRealUNE : LLVMRealOEQ, fl, fr, "feq");
                    emit_store_scalar(ip, i._arg0, OT_BOOL, LLVMBuildZExt(b, eq, word, "feqb"));
                } else if(lr == FT_BOXED && rhs_null) {
                    if(F.vinst[i._arg2]) {
                        emit_store_scalar(ip, i._arg0, OT_BOOL, integer(is_ne ? 1 : 0));
                    } else {
                        auto lt = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(slot_ptr(F, i._arg2)), "lt");
                        auto eq = LLVMBuildICmp(b, is_ne ? LLVMIntNE : LLVMIntEQ, lt, LLVMConstInt(tag_ty, OT_NULL, false), "nulle");
                        emit_store_scalar(ip, i._arg0, OT_BOOL, LLVMBuildZExt(b, eq, word, "nb"));
                    }
                } else if(lr == FT_BOXED && !i._arg3 && rr == FT_BOXED) {
                    if(F.vinst[i._arg2] || F.vinst[i._arg1]) {
                        bool same = (F.vinst[i._arg2] == F.vinst[i._arg1]);
                        emit_store_scalar(ip, i._arg0, OT_BOOL, integer(is_ne ? !same : same));
                    } else {
                        auto lsp = slot_ptr(F, i._arg2), rsp = slot_ptr(F, i._arg1);
                        auto lt = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(lsp), "lt");
                        auto rt = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(rsp), "rt");
                        auto lv = LLVMBuildLoad2(b, word, slot_val_ptr(lsp), "lv");
                        auto rv = LLVMBuildLoad2(b, word, slot_val_ptr(rsp), "rv");
                        auto same_t = LLVMBuildICmp(b, LLVMIntEQ, lt, rt, "st");
                        auto simple_t = LLVMBuildAnd(b,
                            LLVMBuildICmp(b, LLVMIntNE, lt, LLVMConstInt(tag_ty, OT_FLOAT, false), "nf"),
                            LLVMBuildICmp(b, LLVMIntNE, lt, LLVMConstInt(tag_ty, OT_STRING, false), "ns"), "simp");
                        auto fast_bb = LLVMAppendBasicBlockInContext(c, fn, "eqf");
                        auto slow_bb = LLVMAppendBasicBlockInContext(c, fn, "eqs");
                        auto done_bb = LLVMAppendBasicBlockInContext(c, fn, "eqd");
                        LLVMBuildCondBr(b, LLVMBuildAnd(b, same_t, simple_t, "fast"), fast_bb, slow_bb);
                        LLVMPositionBuilderAtEnd(b, fast_bb);
                        auto veq = LLVMBuildICmp(b, is_ne ? LLVMIntNE : LLVMIntEQ, lv, rv, "veq");
                        LLVMBuildStore(b, LLVMBuildZExt(b, veq, word, "veqw"), tmp_bool);
                        LLVMBuildBr(b, done_bb);
                        LLVMPositionBuilderAtEnd(b, slow_bb);
                        auto ok = helper_call((uintptr_t)&gen_eq_slow, word,
                                              {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(is_ne ? 1 : 0),
                                               integer(i._arg2), integer(i._arg1), integer(0), tmp_bool});
                        reload_svals();
                        check_err(ok);
                        LLVMBuildBr(b, done_bb);
                        LLVMPositionBuilderAtEnd(b, done_bb);
                        emit_store_scalar(ip, i._arg0, OT_BOOL, LLVMBuildLoad2(b, word, tmp_bool, "eqr"));
                    }
                } else {
                    materialize_slot(F, i._arg2, lr);
                    if(!i._arg3) materialize_slot(F, i._arg1, rr);
                    auto ok = helper_call((uintptr_t)&gen_eq_slow, word,
                                          {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(is_ne ? 1 : 0),
                                           integer(i._arg2), integer(i._arg1), integer(i._arg3 ? 1 : 0), tmp_bool});
                    reload_svals();
                    check_err(ok);
                    emit_store_scalar(ip, i._arg0, OT_BOOL, LLVMBuildLoad2(b, word, tmp_bool, "eqr"));
                }
                break;
            }
            case _OP_CMP: {
                if(i._arg3 == CMP_3W) {
                    FlowType lr = F.plan.in_ft[ip][i._arg2], rr = F.plan.in_ft[ip][i._arg1];
                    if(lr == FT_INT && rr == FT_INT) {
                        auto lv = load_u(i._arg2), rv = load_u(i._arg1);
                        auto lt = LLVMBuildICmp(b, LLVMIntSLT, lv, rv, "c3lt");
                        auto gt = LLVMBuildICmp(b, LLVMIntSGT, lv, rv, "c3gt");
                        auto r1 = LLVMBuildSelect(b, gt, integer(1), integer(0), "c3g");
                        auto r2 = LLVMBuildSelect(b, lt, integer(-1), r1, "c3r");
                        emit_store_scalar(ip, i._arg0, OT_INTEGER, r2);
                    } else {
                        materialize_slot(F, i._arg2, lr);
                        if(i._arg1 != i._arg2) materialize_slot(F, i._arg1, rr);
                        auto ok = helper_call((uintptr_t)&gen_cmp_slow, word,
                                              {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(CMP_3W),
                                               integer(i._arg2), integer(i._arg1), tmp_bool});
                        reload_svals();
                        check_err(ok);
                        emit_store_scalar(ip, i._arg0, OT_INTEGER, LLVMBuildLoad2(b, word, tmp_bool, "c3w"));
                    }
                } else {
                    auto cond = emit_cmp_val(ip, i._arg3, i._arg2, i._arg1);
                    emit_store_scalar(ip, i._arg0, OT_BOOL, LLVMBuildZExt(b, cond, word, "cmpb"));
                }
                break;
            }
            case _OP_JCMP: {
                auto cond = emit_cmp_val(ip, i._arg3, i._arg2, i._arg0);
                emit_cond_edge_br(F, cond, F.plan.out_ft[ip], ip + 1, ip + 1 + i._arg1, blocks);
                terminal = true;
                break;
            }
            case _OP_JMP:
                emit_edge_br(F, F.plan.out_ft[ip], ip + 1 + i._arg1, blocks);
                terminal = true;
                break;
            case _OP_JZ: {
                if(F.plan.const_jz[ip] == 1) {
                    emit_edge_br(F, F.plan.out_ft[ip], ip + 1, blocks);
                    terminal = true;
                    break;
                }
                if(F.plan.const_jz[ip] == 2) {
                    emit_edge_br(F, F.plan.out_ft[ip], ip + 1 + i._arg1, blocks);
                    terminal = true;
                    break;
                }
                FlowType sf = F.plan.in_ft[ip][i._arg0];
                LLVMValueRef truthy;
                if(sf == FT_INT || sf == FT_BOOL) truthy = LLVMBuildICmp(b, LLVMIntNE, load_u(i._arg0), integer(0), "tn");
                else if(sf == FT_FLOAT) truthy = LLVMBuildFCmp(b, LLVMRealUNE, LLVMBuildBitCast(b, load_u(i._arg0), real, "fv"), LLVMConstReal(real, 0.0), "ft");
                else if(F.vinst[i._arg0]) truthy = LLVMConstInt(LLVMInt1TypeInContext(c), 1, false);
                else {
                    // Inline fast check for OT_NULL / OT_BOOL / OT_INTEGER / OT_INSTANCE!
                    auto sp = slot_ptr(F, i._arg0);
                    auto t = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(sp), "zt");
                    auto is_null = LLVMBuildICmp(b, LLVMIntEQ, t, LLVMConstInt(tag_ty, OT_NULL, false), "zn");
                    auto is_inst = LLVMBuildICmp(b, LLVMIntNE, LLVMBuildAnd(b, t, LLVMConstInt(tag_ty, SQOBJECT_REF_COUNTED, false), "zrc"),
                                                 LLVMConstInt(tag_ty, 0, false), "zobj");
                    auto fast_b = LLVMBuildOr(b, is_null, is_inst, "zfb");
                    auto fbb = LLVMAppendBasicBlockInContext(c, fn, "zf");
                    auto sbb = LLVMAppendBasicBlockInContext(c, fn, "zs");
                    auto dbb = LLVMAppendBasicBlockInContext(c, fn, "zd");
                    LLVMBuildCondBr(b, fast_b, fbb, sbb);
                    LLVMPositionBuilderAtEnd(b, fbb);
                    LLVMBuildStore(b, LLVMBuildZExt(b, is_inst, word, "ziw"), tmp_bool);
                    LLVMBuildBr(b, dbb);
                    LLVMPositionBuilderAtEnd(b, sbb);
                    LLVMBuildStore(b, helper_call((uintptr_t)&gen_is_truthy, word, {sp}), tmp_bool);
                    LLVMBuildBr(b, dbb);
                    LLVMPositionBuilderAtEnd(b, dbb);
                    truthy = LLVMBuildICmp(b, LLVMIntNE, LLVMBuildLoad2(b, word, tmp_bool, "zb"), integer(0), "bt");
                }
                emit_cond_edge_br(F, truthy, F.plan.out_ft[ip], ip + 1, ip + 1 + i._arg1, blocks);
                terminal = true;
                break;
            }
            case _OP_AND: case _OP_OR: {
                FlowType sf = F.plan.in_ft[ip][i._arg2];
                LLVMValueRef truthy;
                if(sf == FT_INT || sf == FT_BOOL) truthy = LLVMBuildICmp(b, LLVMIntNE, load_u(i._arg2), integer(0), "tn");
                else if(sf == FT_FLOAT) truthy = LLVMBuildFCmp(b, LLVMRealUNE, LLVMBuildBitCast(b, load_u(i._arg2), real, "fv"), LLVMConstReal(real, 0.0), "ft");
                else if(F.vinst[i._arg2]) truthy = LLVMConstInt(LLVMInt1TypeInContext(c), 1, false);
                else truthy = LLVMBuildICmp(b, LLVMIntNE, helper_call((uintptr_t)&gen_is_truthy, word, {slot_ptr(F, i._arg2)}), integer(0), "bt");
                auto is_short = (i.op == _OP_AND) ? LLVMBuildNot(b, truthy, "sc") : truthy;
                auto taken = LLVMAppendBasicBlockInContext(c, fn, "short");
                auto fall = LLVMAppendBasicBlockInContext(c, fn, "sfall");
                LLVMBuildCondBr(b, is_short, taken, fall);
                std::vector<VInst *> saved_vinst = F.vinst;
                std::vector<SQClass *> saved_kcls = F.known_inst_cls;
                std::vector<LLVMValueRef> saved_kptr = F.known_inst_ptr;
                bool saved_ep = epoch_dirty;
                LLVMPositionBuilderAtEnd(b, fall);
                emit_edge_br(F, F.plan.out_ft[ip], ip + 1, blocks);
                F.vinst = saved_vinst;
                F.known_inst_cls = saved_kcls;
                F.known_inst_ptr = saved_kptr;
                epoch_dirty = saved_ep;
                LLVMPositionBuilderAtEnd(b, taken);
                SQInteger target = ip + 1 + i._arg1;
                std::vector<FlowType> sc_out = F.plan.out_ft[ip];
                FlowType dt = F.plan.in_ft[target][i._arg0];
                if(is_unboxed(dt) && dt == sf) {
                    clear_vinst(F, i._arg0);
                    store_u(i._arg0, load_u(i._arg2));
                    sc_out[i._arg0] = sf;
                } else if(is_unboxed(sf)) {
                    clear_vinst(F, i._arg0);
                    mark_dirty(F, i._arg0);
                    store_scalar_slot_fast(slot_ptr(F, i._arg0), sq_type_of_ft(sf), load_u(i._arg2));
                    sc_out[i._arg0] = FT_BOXED;
                } else if(F.vinst[i._arg2]) {
                    set_vinst(F, i._arg0, F.vinst[i._arg2]);
                    sc_out[i._arg0] = FT_BOXED;
                } else {
                    clear_vinst(F, i._arg0);
                    mark_dirty(F, i._arg0);
                    copy_slot_fast(slot_ptr(F, i._arg0), slot_ptr(F, i._arg2));
                    sc_out[i._arg0] = FT_BOXED;
                }
                emit_edge_br(F, sc_out, target, blocks);
                terminal = true;
                break;
            }
            case _OP_GETK: case _OP_GET: {
                SQInteger recv_reg = (i.op == _OP_GETK) ? i._arg2 : i._arg1;
                bool is_k = (i.op == _OP_GETK);
                FlowType outt = F.plan.out_ft[ip][i._arg0];
                if(!F.plan.member_shapes[ip].empty()) {
                    if(VInst *vi = F.vinst[recv_reg]) {
                        for(const auto &ps : F.plan.member_shapes[ip]) {
                            if(ps.cls == vi->cls) {
                                auto ft = LLVMBuildLoad2(b, tag_ty, vi->field_tag[ps.field_idx], "vft");
                                auto fv = LLVMBuildLoad2(b, word, vi->field_val[ps.field_idx], "vfv");
                                if(is_unboxed(outt)) {
                                    guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, ft, LLVMConstInt(tag_ty, sq_type_of_ft(outt), false), "vftok"), ip);
                                    store_u_at(ip, i._arg0, fv);
                                } else {
                                    clear_vinst(F, i._arg0);
                                    mark_dirty(F, i._arg0, true);
                                    auto dsp = slot_ptr(F, i._arg0);
                                    null_slot_fast(dsp);
                                    LLVMBuildStore(b, ft, slot_type_ptr(dsp));
                                    LLVMBuildStore(b, fv, slot_val_ptr(dsp));
                                }
                                goto get_done;
                            }
                        }
                    }
                    if(recv_reg >= 0 && recv_reg < (SQInteger)F.known_inst_cls.size() && F.known_inst_cls[recv_reg]) {
                        SQClass *kcls = F.known_inst_cls[recv_reg];
                        LLVMValueRef kinst = F.known_inst_ptr[recv_reg];
                        for(const auto &ps : F.plan.member_shapes[ip]) {
                            if(ps.cls == kcls) {
                                auto fsp = byte_gep(kinst, (SQInteger)offsetof(SQInstance, _values) + ps.field_idx * (SQInteger)sizeof(SQObjectPtr), "fsp");
                                if(is_unboxed(outt)) {
                                    auto ft = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(fsp), "ft");
                                    guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, ft, LLVMConstInt(tag_ty, sq_type_of_ft(outt), false), "ftok"), ip);
                                    store_u_at(ip, i._arg0, LLVMBuildLoad2(b, word, slot_val_ptr(fsp), "fv"));
                                } else {
                                    clear_vinst(F, i._arg0);
                                    mark_dirty(F, i._arg0);
                                    auto ft = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(fsp), "ft");
                                    auto is_wr = LLVMBuildICmp(b, LLVMIntEQ, ft, LLVMConstInt(tag_ty, OT_WEAKREF, false), "iwr");
                                    auto nwr_bb = LLVMAppendBasicBlockInContext(c, fn, "gnwr");
                                    auto wr_bb = LLVMAppendBasicBlockInContext(c, fn, "gwr");
                                    auto kd_bb = LLVMAppendBasicBlockInContext(c, fn, "gkd");
                                    LLVMBuildCondBr(b, is_wr, wr_bb, nwr_bb);
                                    LLVMPositionBuilderAtEnd(b, wr_bb);
                                    helper_call((uintptr_t)&gen_deref_copy, void_ty, {slot_ptr(F, i._arg0), fsp});
                                    LLVMBuildBr(b, kd_bb);
                                    LLVMPositionBuilderAtEnd(b, nwr_bb);
                                    copy_slot_fast(slot_ptr(F, i._arg0), fsp);
                                    LLVMBuildBr(b, kd_bb);
                                    LLVMPositionBuilderAtEnd(b, kd_bb);
                                }
                                goto get_done;
                            }
                        }
                    }
                    {
                    auto rsp = slot_ptr(F, recv_reg);
                    guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(rsp), "rt"),
                                                 LLVMConstInt(tag_ty, OT_INSTANCE, false), "is_inst"), ip);
                    auto inst_p = LLVMBuildLoad2(b, pointer, slot_val_ptr(rsp), "inst");
                    auto cls_p = LLVMBuildLoad2(b, pointer, byte_gep(inst_p, (SQInteger)offsetof(SQInstance, _class), "cp"), "cls");
                    auto done_bb = LLVMAppendBasicBlockInContext(c, fn, "gd");
                    for(size_t k = 0; k < F.plan.member_shapes[ip].size(); ++k) {
                        const auto &ps = F.plan.member_shapes[ip][k];
                        auto hit_bb = LLVMAppendBasicBlockInContext(c, fn, "gh");
                        auto miss_bb = (k + 1 < F.plan.member_shapes[ip].size()) ? LLVMAppendBasicBlockInContext(c, fn, "gm") : get_deopt_site(F, ip);
                        LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, cls_p, ptr_const((uintptr_t)ps.cls), "cm"), hit_bb, miss_bb);
                        LLVMPositionBuilderAtEnd(b, hit_bb);
                        auto fsp = byte_gep(inst_p, (SQInteger)offsetof(SQInstance, _values) + ps.field_idx * (SQInteger)sizeof(SQObjectPtr), "fsp");
                        if(is_unboxed(outt)) {
                            auto ft = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(fsp), "ft");
                            guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, ft, LLVMConstInt(tag_ty, sq_type_of_ft(outt), false), "ftok"), ip);
                            store_u_at(ip, i._arg0, LLVMBuildLoad2(b, word, slot_val_ptr(fsp), "fv"));
                        } else {
                            clear_vinst(F, i._arg0);
                            mark_dirty(F, i._arg0);
                            auto ft = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(fsp), "ft");
                            auto is_wr = LLVMBuildICmp(b, LLVMIntEQ, ft, LLVMConstInt(tag_ty, OT_WEAKREF, false), "iwr");
                            auto nwr_bb = LLVMAppendBasicBlockInContext(c, fn, "gnwr");
                            auto wr_bb = LLVMAppendBasicBlockInContext(c, fn, "gwr");
                            LLVMBuildCondBr(b, is_wr, wr_bb, nwr_bb);
                            LLVMPositionBuilderAtEnd(b, wr_bb);
                            helper_call((uintptr_t)&gen_deref_copy, void_ty, {slot_ptr(F, i._arg0), fsp});
                            LLVMBuildBr(b, done_bb);
                            LLVMPositionBuilderAtEnd(b, nwr_bb);
                            copy_slot_fast(slot_ptr(F, i._arg0), fsp);
                        }
                        LLVMBuildBr(b, done_bb);
                        if(k + 1 < F.plan.member_shapes[ip].size()) LLVMPositionBuilderAtEnd(b, miss_bb);
                    }
                    LLVMPositionBuilderAtEnd(b, done_bb);
                    if(F.plan.member_shapes[ip].size() == 1 && i._arg0 != recv_reg) {
                        set_known_inst(F, recv_reg, F.plan.member_shapes[ip][0].cls, inst_p);
                    }
                    }
                    get_done:
                    break;
                }
                bool fb_arr = (fb && ip < (SQInteger)fb->sites.size() &&
                               fb->sites[ip].lhs_types == SQ_FB_ARRAY &&
                               fb->sites[ip].rhs_types == SQ_FB_INT);
                if(fb_arr && ((is_k && sq_type(p->_literals[i._arg1]) == OT_INTEGER) || (!is_k && F.plan.in_ft[ip][i._arg2] == FT_INT))) {
                    auto rsp = slot_ptr(F, recv_reg);
                    guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(rsp), "at"),
                                                 LLVMConstInt(tag_ty, OT_ARRAY, false), "is_arr"), ip);
                    auto arr_p = LLVMBuildLoad2(b, pointer, slot_val_ptr(rsp), "arr");
                    auto sz = LLVMBuildLoad2(b, word, byte_gep(arr_p, SQArray::RawSizeOffset(), "aszp"), "asz");
                    auto idx = is_k ? integer(_integer(p->_literals[i._arg1])) : load_u(i._arg2);
                    guard_deopt(F, LLVMBuildICmp(b, LLVMIntULT, idx, sz, "ab"), ip);
                    auto vals_p = LLVMBuildLoad2(b, pointer, byte_gep(arr_p, SQArray::RawValuesOffset(), "avpp"), "avp");
                    auto off = LLVMBuildMul(b, idx, integer((SQInteger)sizeof(SQObjectPtr)), "aoff");
                    auto esp = LLVMBuildGEP2(b, i8, vals_p, &off, 1, "esp");
                    if(is_unboxed(outt)) {
                        guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(esp), "et"),
                                                     LLVMConstInt(tag_ty, sq_type_of_ft(outt), false), "etok"), ip);
                        store_u(i._arg0, LLVMBuildLoad2(b, word, slot_val_ptr(esp), "ev"));
                    } else {
                        mark_dirty(F, i._arg0);
                        auto et = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(esp), "et");
                        auto is_wr = LLVMBuildICmp(b, LLVMIntEQ, et, LLVMConstInt(tag_ty, OT_WEAKREF, false), "ewr");
                        auto fbb = LLVMAppendBasicBlockInContext(c, fn, "af");
                        auto sbb = LLVMAppendBasicBlockInContext(c, fn, "as");
                        auto dbb = LLVMAppendBasicBlockInContext(c, fn, "ad");
                        LLVMBuildCondBr(b, is_wr, sbb, fbb);
                        LLVMPositionBuilderAtEnd(b, sbb);
                        helper_call((uintptr_t)&gen_deref_copy, void_ty, {slot_ptr(F, i._arg0), esp});
                        LLVMBuildBr(b, dbb);
                        LLVMPositionBuilderAtEnd(b, fbb);
                        copy_slot_fast(slot_ptr(F, i._arg0), esp);
                        LLVMBuildBr(b, dbb);
                        LLVMPositionBuilderAtEnd(b, dbb);
                    }
                    break;
                }
                if(F.parent != nullptr && fb && ip < (SQInteger)fb->sites.size() && fb->sites[ip].lhs_types == 0) {
                    LLVMBuildBr(b, get_deopt_site(F, ip));
                    terminal = true;
                    break;
                }
                if(!is_k) materialize_slot(F, i._arg2, F.plan.in_ft[ip][i._arg2]);
                materialize_slot(F, recv_reg, F.plan.in_ft[ip][recv_reg]);
                auto ok = helper_call((uintptr_t)&gen_get_general, word,
                                      {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(i._arg0),
                                       integer(recv_reg), integer(is_k ? i._arg1 : i._arg2), integer(is_k ? 1 : 0)});
                reload_svals();
                check_err(ok);
                epoch_dirty = true;
                mark_dirty(F, i._arg0);
                if(is_unboxed(outt)) {
                    auto sp = slot_ptr(F, i._arg0);
                    guard_post_unbox(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(sp), "gt"),
                                                      LLVMConstInt(tag_ty, sq_type_of_ft(outt), false), "gtok"), ip, i._arg0);
                    store_u(i._arg0, LLVMBuildLoad2(b, word, slot_val_ptr(sp), "gv"));
                }
                break;
            }
            case _OP_SET: {
                if(!F.plan.member_shapes[ip].empty()) {
                    FlowType vf = F.plan.in_ft[ip][i._arg3];
                    if(i._arg1 == 0 && F.known_this_cls != nullptr && F.known_this_vinst != nullptr && is_unboxed(vf)) {
                        for(const auto &ps : F.plan.member_shapes[ip]) {
                            if(ps.cls == F.known_this_cls) {
                                auto uval = load_u(i._arg3);
                                LLVMBuildStore(b, LLVMConstInt(tag_ty, sq_type_of_ft(vf), false), F.known_this_vinst->field_tag[ps.field_idx]);
                                LLVMBuildStore(b, uval, F.known_this_vinst->field_val[ps.field_idx]);
                                if(i._arg0 != 255) emit_store_scalar(ip, i._arg0, sq_type_of_ft(vf), uval);
                                goto set_done;
                            }
                        }
                    }
                    if(i._arg1 == 0 && F.known_this_cls != nullptr && F.known_this_inst != nullptr) {
                        for(const auto &ps : F.plan.member_shapes[ip]) {
                            if(ps.cls == F.known_this_cls) {
                                auto fsp = byte_gep(F.known_this_inst, (SQInteger)offsetof(SQInstance, _values) + ps.field_idx * (SQInteger)sizeof(SQObjectPtr), "fsp");
                                if(is_unboxed(vf)) {
                                    if(F.known_this_cls->_all_scalar_defaults) {
                                        LLVMBuildStore(b, LLVMConstInt(tag_ty, sq_type_of_ft(vf), false), slot_type_ptr(fsp));
                                        LLVMBuildStore(b, load_u(i._arg3), slot_val_ptr(fsp));
                                    } else {
                                        store_scalar_slot_fast(fsp, sq_type_of_ft(vf), load_u(i._arg3));
                                    }
                                } else {
                                    copy_slot_fast(fsp, slot_ptr(F, i._arg3));
                                }
                                if(i._arg0 != 255) {
                                    if(is_unboxed(vf)) emit_store_scalar(ip, i._arg0, sq_type_of_ft(vf), load_u(i._arg3));
                                    else { clear_vinst(F, i._arg0); mark_dirty(F, i._arg0); copy_slot_fast(slot_ptr(F, i._arg0), slot_ptr(F, i._arg3)); }
                                }
                                goto set_done;
                            }
                        }
                    }
                    if(VInst *vi = F.vinst[i._arg1]) {
                        if(is_unboxed(vf)) {
                            for(const auto &ps : F.plan.member_shapes[ip]) {
                                if(ps.cls == vi->cls) {
                                    auto uval = load_u(i._arg3);
                                    LLVMBuildStore(b, LLVMConstInt(tag_ty, sq_type_of_ft(vf), false), vi->field_tag[ps.field_idx]);
                                    LLVMBuildStore(b, uval, vi->field_val[ps.field_idx]);
                                    if(i._arg0 != 255) emit_store_scalar(ip, i._arg0, sq_type_of_ft(vf), uval);
                                    goto set_done;
                                }
                            }
                        }
                    }
                    if(i._arg1 < (SQInteger)F.known_inst_cls.size() && F.known_inst_cls[i._arg1]) {
                        SQClass *kcls = F.known_inst_cls[i._arg1];
                        LLVMValueRef kinst = F.known_inst_ptr[i._arg1];
                        for(const auto &ps : F.plan.member_shapes[ip]) {
                            if(ps.cls == kcls) {
                                auto fsp = byte_gep(kinst, (SQInteger)offsetof(SQInstance, _values) + ps.field_idx * (SQInteger)sizeof(SQObjectPtr), "fsp");
                                if(!is_unboxed(vf) && i._arg3 >= 0 && i._arg3 < (SQInteger)F.vinst.size() && F.vinst[i._arg3]) {
                                    if(try_emit_store_vinst_inplace(F, ip, i, fsp, i._arg3, F.vinst[i._arg3])) {
                                        goto set_done;
                                    }
                                    materialize_vinst(F, F.vinst[i._arg3]);
                                }
                                if(is_unboxed(vf)) {
                                    store_scalar_slot_fast(fsp, sq_type_of_ft(vf), load_u(i._arg3));
                                } else {
                                    copy_slot_fast(fsp, slot_ptr(F, i._arg3));
                                }
                                if(i._arg0 != 255) {
                                    if(is_unboxed(vf)) emit_store_scalar(ip, i._arg0, sq_type_of_ft(vf), load_u(i._arg3));
                                    else { clear_vinst(F, i._arg0); mark_dirty(F, i._arg0); copy_slot_fast(slot_ptr(F, i._arg0), slot_ptr(F, i._arg3)); }
                                }
                                goto set_done;
                            }
                        }
                    }
                    {
                    bool dst_dead = (i._arg0 == 255) || !(ip + 1 < N && F.plan.analysis.live_in[ip + 1].test(i._arg0));
                    bool can_mono_inplace = (!is_unboxed(vf) && F.plan.member_shapes[ip].size() == 1 &&
                                             i._arg3 >= 0 && i._arg3 < (SQInteger)F.vinst.size() && F.vinst[i._arg3] != nullptr &&
                                             dst_dead && !(ip + 1 < N && F.plan.analysis.live_in[ip + 1].test(i._arg3)) &&
                                             !vinst_has_other_ref(F, F.vinst[i._arg3], i._arg3));
                    if(!can_mono_inplace && !is_unboxed(vf) && i._arg3 >= 0 && i._arg3 < (SQInteger)F.vinst.size() && F.vinst[i._arg3]) {
                        materialize_vinst(F, F.vinst[i._arg3]);
                    }
                    auto rsp = slot_ptr(F, i._arg1);
                    guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(rsp), "rt"),
                                                 LLVMConstInt(tag_ty, OT_INSTANCE, false), "is_inst"), ip);
                    auto inst_p = LLVMBuildLoad2(b, pointer, slot_val_ptr(rsp), "inst");
                    auto cls_p = LLVMBuildLoad2(b, pointer, byte_gep(inst_p, (SQInteger)offsetof(SQInstance, _class), "cp"), "cls");
                    auto done_bb = LLVMAppendBasicBlockInContext(c, fn, "sd");
                    for(size_t k = 0; k < F.plan.member_shapes[ip].size(); ++k) {
                        const auto &ps = F.plan.member_shapes[ip][k];
                        auto hit_bb = LLVMAppendBasicBlockInContext(c, fn, "sh");
                        auto miss_bb = (k + 1 < F.plan.member_shapes[ip].size()) ? LLVMAppendBasicBlockInContext(c, fn, "sm") : get_deopt_site(F, ip);
                        LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, cls_p, ptr_const((uintptr_t)ps.cls), "cm"), hit_bb, miss_bb);
                        LLVMPositionBuilderAtEnd(b, hit_bb);
                        auto fsp = byte_gep(inst_p, (SQInteger)offsetof(SQInstance, _values) + ps.field_idx * (SQInteger)sizeof(SQObjectPtr), "fsp");
                        if(can_mono_inplace && try_emit_store_vinst_inplace(F, ip, i, fsp, i._arg3, F.vinst[i._arg3])) {
                            // Reused field instance in-place!
                        } else if(is_unboxed(vf)) {
                            store_scalar_slot_fast(fsp, sq_type_of_ft(vf), load_u(i._arg3));
                        } else {
                            copy_slot_fast(fsp, slot_ptr(F, i._arg3));
                        }
                        LLVMBuildBr(b, done_bb);
                        if(k + 1 < F.plan.member_shapes[ip].size()) LLVMPositionBuilderAtEnd(b, miss_bb);
                    }
                    LLVMPositionBuilderAtEnd(b, done_bb);
                    if(F.plan.member_shapes[ip].size() == 1 && i._arg0 != i._arg1) {
                        set_known_inst(F, i._arg1, F.plan.member_shapes[ip][0].cls, inst_p);
                    }
                    if(!dst_dead) {
                        if(is_unboxed(vf)) emit_store_scalar(ip, i._arg0, sq_type_of_ft(vf), load_u(i._arg3));
                        else { clear_vinst(F, i._arg0); mark_dirty(F, i._arg0); copy_slot_fast(slot_ptr(F, i._arg0), slot_ptr(F, i._arg3)); }
                    }
                    }
                    set_done:
                    break;
                }
                materialize_slot(F, i._arg1, F.plan.in_ft[ip][i._arg1]);
                materialize_slot(F, i._arg2, F.plan.in_ft[ip][i._arg2]);
                materialize_slot(F, i._arg3, F.plan.in_ft[ip][i._arg3]);
                auto ok = helper_call((uintptr_t)&gen_set_general, word,
                                      {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(i._arg0),
                                       integer(i._arg1), integer(i._arg2), integer(i._arg3)});
                reload_svals();
                check_err(ok);
                epoch_dirty = true;
                if(i._arg0 != 255) {
                    mark_dirty(F, i._arg0);
                    if(is_unboxed(F.plan.out_ft[ip][i._arg0])) {
                        if(is_unboxed(F.plan.in_ft[ip][i._arg3])) store_u(i._arg0, load_u(i._arg3));
                        else {
                            auto sp = slot_ptr(F, i._arg0);
                            guard_post_unbox(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(sp), "st"),
                                                              LLVMConstInt(tag_ty, sq_type_of_ft(F.plan.out_ft[ip][i._arg0]), false), "stok"), ip, i._arg0);
                            store_u(i._arg0, LLVMBuildLoad2(b, word, slot_val_ptr(sp), "sv"));
                        }
                    }
                }
                break;
            }
            case _OP_NEWSLOT:
                materialize_slot(F, i._arg1, F.plan.in_ft[ip][i._arg1]);
                materialize_slot(F, i._arg2, F.plan.in_ft[ip][i._arg2]);
                materialize_slot(F, i._arg3, F.plan.in_ft[ip][i._arg3]);
                check_err(helper_call((uintptr_t)&gen_newslot, word,
                                      {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(i._arg0),
                                       integer(i._arg1), integer(i._arg2), integer(i._arg3)}));
                reload_svals();
                epoch_dirty = true;
                if(i._arg0 != 255) mark_dirty(F, i._arg0);
                break;
            case _OP_DELETE:
                materialize_slot(F, i._arg1, F.plan.in_ft[ip][i._arg1]);
                materialize_slot(F, i._arg2, F.plan.in_ft[ip][i._arg2]);
                check_err(helper_call((uintptr_t)&gen_delete, word,
                                      {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(i._arg0),
                                       integer(i._arg1), integer(i._arg2)}));
                reload_svals();
                epoch_dirty = true;
                mark_dirty(F, i._arg0);
                break;
            case _OP_EXISTS: {
                materialize_slot(F, i._arg1, F.plan.in_ft[ip][i._arg1]);
                materialize_slot(F, i._arg2, F.plan.in_ft[ip][i._arg2]);
                bool u = is_unboxed(F.plan.out_ft[ip][i._arg0]);
                auto ex = helper_call((uintptr_t)&gen_exists, word,
                                      {vm_p, frame_sbase_i64(F), integer(u ? -1 : (SQInteger)i._arg0),
                                       integer(i._arg1), integer(i._arg2)});
                if(u) store_u(i._arg0, ex);
                else mark_dirty(F, i._arg0);
                break;
            }
            case _OP_NEWOBJ:
                if(i._arg3 == NOT_CLASS) {
                    if(i._arg1 != -1) materialize_slot(F, i._arg1, F.plan.in_ft[ip][i._arg1]);
                    if(i._arg2 != 255) materialize_slot(F, i._arg2, F.plan.in_ft[ip][i._arg2]);
                }
                check_err(helper_call((uintptr_t)&gen_newobj, word,
                                      {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(i._arg0),
                                       integer(i._arg1), integer(i._arg3)}));
                reload_svals();
                epoch_dirty = true;
                mark_dirty(F, i._arg0);
                break;
            case _OP_APPENDARRAY:
                if(i._arg2 == AAT_STACK) materialize_slot(F, i._arg1, F.plan.in_ft[ip][i._arg1]);
                check_err(helper_call((uintptr_t)&gen_appendarray, word,
                                      {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(i._arg0),
                                       integer(i._arg1), integer(i._arg2)}));
                break;
            case _OP_CLOSURE: {
                SQFunctionProto *sub = _funcproto(p->_functions[i._arg1]);
                if(i._arg2 != 255) materialize_slot(F, i._arg2, F.plan.in_ft[ip][i._arg2]);
                for(SQInteger d = 0; d < sub->_ndefaultparams; ++d) {
                    SQInteger dreg = sub->_defaultparams[d];
                    materialize_slot(F, dreg, F.plan.in_ft[ip][dreg]);
                }
                check_err(helper_call((uintptr_t)&gen_closure_op, word,
                                      {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(i._arg0),
                                       integer(i._arg1), integer(i._arg2)}));
                reload_svals();
                mark_dirty(F, i._arg0);
                break;
            }
            case _OP_CLOSE:
                helper_call((uintptr_t)&gen_close_outers, void_ty, {vm_p, frame_sbase_i64(F), integer(i._arg1)});
                break;
            case _OP_GETOUTER: {
                auto ov_arr = LLVMBuildLoad2(b, pointer, byte_gep(F.clo_v, (SQInteger)offsetof(SQClosure, _outervalues), "ovp"), "ov");
                auto ov_sp = byte_gep(ov_arr, i._arg1 * (SQInteger)sizeof(SQObjectPtr), "osp");
                auto outer_p = LLVMBuildLoad2(b, pointer, slot_val_ptr(ov_sp), "op");
                auto vp = LLVMBuildLoad2(b, pointer, byte_gep(outer_p, (SQInteger)offsetof(SQOuter, _valptr), "vpp"), "vp");
                FlowType outt = F.plan.out_ft[ip][i._arg0];
                if(is_unboxed(outt)) {
                    guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(vp), "ot"),
                                                 LLVMConstInt(tag_ty, sq_type_of_ft(outt), false), "otok"), ip);
                    store_u(i._arg0, LLVMBuildLoad2(b, word, slot_val_ptr(vp), "ovv"));
                } else {
                    mark_dirty(F, i._arg0);
                    copy_slot_fast(slot_ptr(F, i._arg0), vp);
                }
                break;
            }
            case _OP_SETOUTER: {
                auto ov_arr = LLVMBuildLoad2(b, pointer, byte_gep(F.clo_v, (SQInteger)offsetof(SQClosure, _outervalues), "ovp"), "ov");
                auto ov_sp = byte_gep(ov_arr, i._arg1 * (SQInteger)sizeof(SQObjectPtr), "osp");
                auto outer_p = LLVMBuildLoad2(b, pointer, slot_val_ptr(ov_sp), "op");
                auto vp = LLVMBuildLoad2(b, pointer, byte_gep(outer_p, (SQInteger)offsetof(SQOuter, _valptr), "vpp"), "vp");
                FlowType vf = F.plan.in_ft[ip][i._arg2];
                if(is_unboxed(vf)) {
                    auto uval = load_u(i._arg2);
                    store_scalar_slot_fast(vp, sq_type_of_ft(vf), uval);
                    if(i._arg0 != 255) emit_store_scalar(ip, i._arg0, sq_type_of_ft(vf), uval);
                } else {
                    copy_slot_fast(vp, slot_ptr(F, i._arg2));
                    if(i._arg0 != 255) { mark_dirty(F, i._arg0); copy_slot_fast(slot_ptr(F, i._arg0), slot_ptr(F, i._arg2)); }
                }
                break;
            }
            case _OP_INSTANCEOF: {
                if(ip + 1 < N && F.plan.const_jz[ip + 1] == 2) {
                    if(F.plan.analysis.live_in[ip + 1].test(i._arg0)) {
                        emit_store_scalar(ip, i._arg0, OT_BOOL, integer(0));
                    }
                    break;
                }
                SQClass *known_lhs_cls = nullptr;
                if(i._arg2 < (SQInteger)F.vinst.size() && F.vinst[i._arg2]) {
                    known_lhs_cls = F.vinst[i._arg2]->cls;
                } else if(i._arg2 < (SQInteger)F.known_inst_cls.size() && F.known_inst_cls[i._arg2]) {
                    known_lhs_cls = F.known_inst_cls[i._arg2];
                }
                if(known_lhs_cls != nullptr && known_lhs_cls->_base == nullptr) {
                    auto csp = slot_ptr(F, i._arg1);
                    guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(csp), "iot"),
                                                 LLVMConstInt(tag_ty, OT_CLASS, false), "ioc"), ip);
                    auto cval = LLVMBuildLoad2(b, pointer, slot_val_ptr(csp), "iov");
                    auto eq = LLVMBuildICmp(b, LLVMIntEQ, cval, ptr_const((uintptr_t)known_lhs_cls), "ioeq");
                    emit_store_scalar(ip, i._arg0, OT_BOOL, LLVMBuildZExt(b, eq, word, "iob"));
                    break;
                }
                materialize_slot(F, i._arg1, F.plan.in_ft[ip][i._arg1]);
                materialize_slot(F, i._arg2, F.plan.in_ft[ip][i._arg2]);
                check_err(helper_call((uintptr_t)&gen_instanceof, word,
                                      {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(i._arg0),
                                       integer(i._arg1), integer(i._arg2)}));
                mark_dirty(F, i._arg0);
                if(is_unboxed(F.plan.out_ft[ip][i._arg0]))
                    store_u(i._arg0, LLVMBuildLoad2(b, word, slot_val_ptr(slot_ptr(F, i._arg0)), "iv"));
                break;
            }
            case _OP_TYPEOF:
                materialize_slot(F, i._arg1, F.plan.in_ft[ip][i._arg1]);
                check_err(helper_call((uintptr_t)&gen_typeof, word,
                                      {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(i._arg0), integer(i._arg1)}));
                reload_svals();
                mark_dirty(F, i._arg0);
                break;
            case _OP_CLONE:
                materialize_slot(F, i._arg1, F.plan.in_ft[ip][i._arg1]);
                check_err(helper_call((uintptr_t)&gen_clone, word,
                                      {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(i._arg0), integer(i._arg1)}));
                reload_svals();
                epoch_dirty = true;
                mark_dirty(F, i._arg0);
                break;
            case _OP_FOREACH: {
                materialize_slot(F, i._arg0, F.plan.in_ft[ip][i._arg0]);
                auto csp = slot_ptr(F, i._arg0);
                auto ct = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(csp), "fet");
                auto arr_bb = LLVMAppendBasicBlockInContext(c, fn, "fe_arr");
                auto slow_bb = LLVMAppendBasicBlockInContext(c, fn, "fe_slw");
                LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, ct, LLVMConstInt(tag_ty, OT_ARRAY, false), "feia"), arr_bb, slow_bb);

                std::vector<VInst *> saved_vinst = F.vinst;
                std::vector<SQClass *> saved_kcls = F.known_inst_cls;
                std::vector<LLVMValueRef> saved_kptr = F.known_inst_ptr;
                bool saved_ep = epoch_dirty;

                // Fast inline OT_ARRAY foreach!
                LLVMPositionBuilderAtEnd(b, arr_bb);
                auto arr_p = LLVMBuildLoad2(b, pointer, slot_val_ptr(csp), "fearr");
                auto sz = LLVMBuildLoad2(b, word, byte_gep(arr_p, SQArray::RawSizeOffset(), "feszp"), "fesz");
                auto ref_sp = slot_ptr(F, i._arg2 + 2);
                auto ref_t = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(ref_sp), "fert");
                auto ref_v = LLVMBuildLoad2(b, word, slot_val_ptr(ref_sp), "ferv");
                auto is_null_ref = LLVMBuildICmp(b, LLVMIntEQ, ref_t, LLVMConstInt(tag_ty, OT_NULL, false), "fern");
                auto idx = LLVMBuildSelect(b, is_null_ref, integer(0), ref_v, "feidx");
                auto has_more = LLVMBuildICmp(b, LLVMIntULT, idx, sz, "femore");
                auto arr_step_bb = LLVMAppendBasicBlockInContext(c, fn, "fe_ast");
                auto arr_exit_bb = LLVMAppendBasicBlockInContext(c, fn, "fe_aex");
                LLVMBuildCondBr(b, has_more, arr_step_bb, arr_exit_bb);

                LLVMPositionBuilderAtEnd(b, arr_exit_bb);
                emit_edge_br(F, F.plan.out_ft[ip], ip + 1 + i._arg1, blocks);

                F.vinst = saved_vinst;
                F.known_inst_cls = saved_kcls;
                F.known_inst_ptr = saved_kptr;
                epoch_dirty = saved_ep;
                LLVMPositionBuilderAtEnd(b, arr_step_bb);
                clear_vinst(F, i._arg2);
                mark_dirty(F, i._arg2);
                store_scalar_slot_fast(slot_ptr(F, i._arg2), OT_INTEGER, idx);
                if(i._arg2 + 1 < S) {
                    clear_vinst(F, i._arg2 + 1);
                    mark_dirty(F, i._arg2 + 1);
                    auto vals_p = LLVMBuildLoad2(b, pointer, byte_gep(arr_p, SQArray::RawValuesOffset(), "fevpp"), "fevp");
                    auto off = LLVMBuildMul(b, idx, integer((SQInteger)sizeof(SQObjectPtr)), "feoff");
                    auto esp = LLVMBuildGEP2(b, i8, vals_p, &off, 1, "feesp");
                    auto et = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(esp), "feet");
                    auto is_wr = LLVMBuildICmp(b, LLVMIntEQ, et, LLVMConstInt(tag_ty, OT_WEAKREF, false), "fewr");
                    auto wr_bb = LLVMAppendBasicBlockInContext(c, fn, "fe_wr");
                    auto nwr_bb = LLVMAppendBasicBlockInContext(c, fn, "fe_nwr");
                    auto cp_done = LLVMAppendBasicBlockInContext(c, fn, "fe_cpd");
                    LLVMBuildCondBr(b, is_wr, wr_bb, nwr_bb);
                    LLVMPositionBuilderAtEnd(b, wr_bb);
                    helper_call((uintptr_t)&gen_deref_copy, void_ty, {slot_ptr(F, i._arg2 + 1), esp});
                    LLVMBuildBr(b, cp_done);
                    LLVMPositionBuilderAtEnd(b, nwr_bb);
                    copy_slot_fast(slot_ptr(F, i._arg2 + 1), esp);
                    LLVMBuildBr(b, cp_done);
                    LLVMPositionBuilderAtEnd(b, cp_done);
                }
                if(i._arg2 + 2 < S) {
                    clear_vinst(F, i._arg2 + 2);
                    mark_dirty(F, i._arg2 + 2);
                    store_scalar_slot_fast(slot_ptr(F, i._arg2 + 2), OT_INTEGER, LLVMBuildAdd(b, idx, integer(1), "feidx1"));
                }
                emit_edge_br(F, F.plan.out_ft[ip], ip + 2, blocks);

                // General fallback (table, string, generator, instance with _nexti)
                F.vinst = saved_vinst;
                F.known_inst_cls = saved_kcls;
                F.known_inst_ptr = saved_kptr;
                epoch_dirty = saved_ep;
                LLVMPositionBuilderAtEnd(b, slow_bb);
                auto st = helper_call((uintptr_t)&gen_foreach, word,
                                      {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(i._arg0), integer(i._arg2)});
                reload_svals();
                check_err(st);
                epoch_dirty = true;
                clear_vinst(F, i._arg2);
                mark_dirty(F, i._arg2);
                if(i._arg2 + 1 < S) { clear_vinst(F, i._arg2 + 1); mark_dirty(F, i._arg2 + 1); }
                if(i._arg2 + 2 < S) { clear_vinst(F, i._arg2 + 2); mark_dirty(F, i._arg2 + 2); }
                auto cont_or_gen = LLVMAppendBasicBlockInContext(c, fn, "fe_cg");
                auto exit_bb = LLVMAppendBasicBlockInContext(c, fn, "fe_ex");
                LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, st, integer(2), "fe_done"), exit_bb, cont_or_gen);
                std::vector<VInst *> saved_vinst2 = F.vinst;
                std::vector<SQClass *> saved_kcls2 = F.known_inst_cls;
                std::vector<LLVMValueRef> saved_kptr2 = F.known_inst_ptr;
                bool saved_ep2 = epoch_dirty;
                LLVMPositionBuilderAtEnd(b, exit_bb);
                emit_edge_br(F, F.plan.out_ft[ip], ip + 1 + i._arg1, blocks);
                F.vinst = saved_vinst2;
                F.known_inst_cls = saved_kcls2;
                F.known_inst_ptr = saved_kptr2;
                epoch_dirty = saved_ep2;
                LLVMPositionBuilderAtEnd(b, cont_or_gen);
                emit_cond_edge_br(F, LLVMBuildICmp(b, LLVMIntEQ, st, integer(3), "fe_gen"),
                                  F.plan.out_ft[ip], ip + 1, ip + 2, blocks);
                terminal = true;
                break;
            }
            case _OP_POSTFOREACH: {
                auto dead = helper_call((uintptr_t)&gen_postforeach, word,
                                        {vm_p, frame_sbase_i64(F), integer(i._arg0)});
                emit_cond_edge_br(F, LLVMBuildICmp(b, LLVMIntNE, dead, integer(0), "pfe_dead"),
                                  F.plan.out_ft[ip], ip + i._arg1, ip + 1, blocks);
                terminal = true;
                break;
            }
            case _OP_PREPCALL: case _OP_PREPCALLK: {
                if(F.parent != nullptr && prep_feeds_cold_call(F.plan, ip)) {
                    LLVMBuildBr(b, get_deopt_site(F, ip));
                    terminal = true;
                    break;
                }
                bool is_k = (i.op == _OP_PREPCALLK);
                materialize_slot(F, i._arg2, F.plan.in_ft[ip][i._arg2]);
                if(!is_k) materialize_slot(F, i._arg1, F.plan.in_ft[ip][i._arg1]);
                check_err(helper_call((uintptr_t)&gen_prepcall, word,
                                      {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(i._arg0),
                                       integer(i._arg1), integer(i._arg2), integer(i._arg3), integer(is_k ? 1 : 0)}));
                reload_svals();
                epoch_dirty = true;
                mark_dirty(F, i._arg0);
                mark_dirty(F, i._arg3);
                break;
            }
            case _OP_CALL: case _OP_TAILCALL: {
                const auto &cs = F.plan.call_specs[ip];
                if(cs.kind == CallSiteSpec::CS_LEN) {
                    emit_epoch_check(F, cs.prep_ip, true);
                    auto rsp = slot_ptr(F, cs.recv_reg);
                    auto rt = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(rsp), "lt");
                    auto rv = LLVMBuildLoad2(b, pointer, slot_val_ptr(rsp), "lv");
                    auto arr_bb = LLVMAppendBasicBlockInContext(c, fn, "la");
                    auto str_chk = LLVMAppendBasicBlockInContext(c, fn, "lsc");
                    auto str_bb = LLVMAppendBasicBlockInContext(c, fn, "ls");
                    auto done_bb = LLVMAppendBasicBlockInContext(c, fn, "ld");
                    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, rt, LLVMConstInt(tag_ty, OT_ARRAY, false), "ia"), arr_bb, str_chk);
                    LLVMPositionBuilderAtEnd(b, arr_bb);
                    LLVMBuildStore(b, LLVMBuildLoad2(b, word, byte_gep(rv, SQArray::RawSizeOffset(), "szp"), "sz"), lres_alloca);
                    LLVMBuildBr(b, done_bb);
                    LLVMPositionBuilderAtEnd(b, str_chk);
                    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, rt, LLVMConstInt(tag_ty, OT_STRING, false), "is"), str_bb, get_deopt_site(F, cs.prep_ip));
                    LLVMPositionBuilderAtEnd(b, str_bb);
                    LLVMBuildStore(b, LLVMBuildLoad2(b, word, byte_gep(rv, (SQInteger)offsetof(SQString, _len), "slp"), "sl"), lres_alloca);
                    LLVMBuildBr(b, done_bb);
                    LLVMPositionBuilderAtEnd(b, done_bb);
                    emit_store_scalar(ip, i._arg0, OT_INTEGER, LLVMBuildLoad2(b, word, lres_alloca, "lv2"));
                    break;
                }
                if(cs.kind == CallSiteSpec::CS_TOFLOAT) {
                    emit_epoch_check(F, cs.prep_ip, true);
                    FlowType rf = F.plan.in_ft[cs.prep_ip][cs.recv_reg];
                    if(rf == FT_INT) {
                        auto fv = LLVMBuildSIToFP(b, load_u(cs.recv_reg), real, "tf");
                        emit_store_scalar(ip, i._arg0, OT_FLOAT, LLVMBuildBitCast(b, fv, word, "tfb"));
                    } else if(rf == FT_FLOAT) {
                        emit_store_scalar(ip, i._arg0, OT_FLOAT, load_u(cs.recv_reg));
                    } else {
                        auto rsp = slot_ptr(F, cs.recv_reg);
                        auto rt = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(rsp), "tft");
                        auto rv = LLVMBuildLoad2(b, word, slot_val_ptr(rsp), "tfv");
                        auto is_f = LLVMBuildICmp(b, LLVMIntEQ, rt, LLVMConstInt(tag_ty, OT_FLOAT, false), "tff");
                        auto is_i = LLVMBuildICmp(b, LLVMIntEQ, rt, LLVMConstInt(tag_ty, OT_INTEGER, false), "tfi");
                        guard_deopt(F, LLVMBuildOr(b, is_f, is_i, "tfn"), cs.prep_ip);
                        auto fv = LLVMBuildSelect(b, is_f, LLVMBuildBitCast(b, rv, real, "tffv"), LLVMBuildSIToFP(b, rv, real, "tfiv"), "tf");
                        emit_store_scalar(ip, i._arg0, OT_FLOAT, LLVMBuildBitCast(b, fv, word, "tfb"));
                    }
                    break;
                }
                if(cs.kind == CallSiteSpec::CS_TOINT) {
                    emit_epoch_check(F, cs.prep_ip, true);
                    FlowType rf = F.plan.in_ft[cs.prep_ip][cs.recv_reg];
                    if(rf == FT_FLOAT) {
                        auto iv = LLVMBuildFPToSI(b, LLVMBuildBitCast(b, load_u(cs.recv_reg), real, "ti"), word, "tiv");
                        emit_store_scalar(ip, i._arg0, OT_INTEGER, iv);
                    } else if(rf == FT_INT) {
                        emit_store_scalar(ip, i._arg0, OT_INTEGER, load_u(cs.recv_reg));
                    } else {
                        auto rsp = slot_ptr(F, cs.recv_reg);
                        auto rt = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(rsp), "tit");
                        auto rv = LLVMBuildLoad2(b, word, slot_val_ptr(rsp), "tiv");
                        auto is_i = LLVMBuildICmp(b, LLVMIntEQ, rt, LLVMConstInt(tag_ty, OT_INTEGER, false), "tii");
                        auto is_f = LLVMBuildICmp(b, LLVMIntEQ, rt, LLVMConstInt(tag_ty, OT_FLOAT, false), "tif");
                        guard_deopt(F, LLVMBuildOr(b, is_i, is_f, "tin"), cs.prep_ip);
                        auto iv = LLVMBuildSelect(b, is_i, rv, LLVMBuildFPToSI(b, LLVMBuildBitCast(b, rv, real, "fv"), word, "ti"), "tires");
                        emit_store_scalar(ip, i._arg0, OT_INTEGER, iv);
                    }
                    break;
                }
                if(cs.kind == CallSiteSpec::CS_TOSTR) {
                    emit_epoch_check(F, cs.prep_ip, true);
                    FlowType rf = F.plan.in_ft[cs.prep_ip][cs.recv_reg];
                    LLVMValueRef iv;
                    if(rf == FT_INT) iv = load_u(cs.recv_reg);
                    else {
                        auto rsp = slot_ptr(F, cs.recv_reg);
                        guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(rsp), "tst"),
                                                     LLVMConstInt(tag_ty, OT_INTEGER, false), "tsi"), cs.prep_ip);
                        iv = LLVMBuildLoad2(b, word, slot_val_ptr(rsp), "tsv");
                    }
                    if(i._arg0 != 255) {
                        mark_dirty(F, i._arg0);
                        helper_call((uintptr_t)&gen_int_tostring, word, {vm_p, slot_ptr(F, i._arg0), iv});
                    }
                    break;
                }
                if(cs.kind == CallSiteSpec::CS_APPEND) {
                    emit_epoch_check(F, cs.prep_ip, true);
                    materialize_slot(F, i._arg2 + 1, F.plan.in_ft[ip][i._arg2 + 1]);
                    if(i._arg0 != 255) mark_dirty(F, i._arg0);
                    auto ok = helper_call((uintptr_t)&gen_arr_append_fast, word,
                                          {slot_ptr(F, cs.recv_reg), slot_ptr(F, i._arg2 + 1),
                                           i._arg0 == 255 ? LLVMConstNull(pointer) : slot_ptr(F, i._arg0)});
                    guard_deopt(F, LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "aok"), cs.prep_ip);
                    break;
                }
                if(cs.kind == CallSiteSpec::CS_NATIVE_MATH) {
                    SQInteger deopt_ip = (cs.prep_ip >= 0) ? cs.prep_ip : ip;
                    if(cs.prep_ip >= 0 && cs.math_recv_cls != nullptr) {
                        emit_epoch_check(F, cs.prep_ip, true);
                        if(cs.recv_reg >= 0 && cs.recv_reg < (SQInteger)F.vinst.size() && F.vinst[cs.recv_reg]) {
                            if(F.vinst[cs.recv_reg]->cls != cs.math_recv_cls) {
                                guard_deopt(F, LLVMConstInt(LLVMInt1TypeInContext(c), 0, false), cs.prep_ip);
                            }
                        } else if(cs.recv_reg >= 0 && cs.recv_reg < (SQInteger)F.known_inst_cls.size() &&
                                  F.known_inst_cls[cs.recv_reg] == cs.math_recv_cls) {
                            // Already guarded OT_INSTANCE of cs.math_recv_cls!
                        } else {
                            auto rsp = slot_ptr(F, cs.recv_reg);
                            guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(rsp), "mrt"),
                                                         LLVMConstInt(tag_ty, OT_INSTANCE, false), "mri"), cs.prep_ip);
                            auto inst_p = LLVMBuildLoad2(b, pointer, slot_val_ptr(rsp), "minst");
                            auto cls_p = LLVMBuildLoad2(b, pointer, byte_gep(inst_p, (SQInteger)offsetof(SQInstance, _class), "mcp"), "mcls");
                            guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, cls_p, ptr_const((uintptr_t)cs.math_recv_cls), "mcm"), cs.prep_ip);
                            set_known_inst(F, cs.recv_reg, cs.math_recv_cls, inst_p);
                        }
                    } else {
                        auto fsp = slot_ptr(F, i._arg1);
                        guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(fsp), "nt"),
                                                     LLVMConstInt(tag_ty, OT_NATIVECLOSURE, false), "isnc"), ip);
                        auto ncptr = LLVMBuildLoad2(b, pointer, slot_val_ptr(fsp), "ncp");
                        auto fnp = LLVMBuildLoad2(b, pointer, byte_gep(ncptr, (SQInteger)offsetof(SQNativeClosure, _function), "nfp"), "nf");
                        auto envp = LLVMBuildLoad2(b, pointer, byte_gep(ncptr, (SQInteger)offsetof(SQNativeClosure, _env), "nep"), "ne");
                        guard_deopt(F, LLVMBuildAnd(b,
                            LLVMBuildICmp(b, LLVMIntEQ, fnp, ptr_const((uintptr_t)cs.native_fn), "nfm"),
                            LLVMBuildICmp(b, LLVMIntEQ, envp, LLVMConstNull(pointer), "nne"), "ncok"), ip);
                    }

                    bool preserve_int = (cs.math_op == CallSiteSpec::MO_ABS_F || cs.math_op == CallSiteSpec::MO_MIN_F ||
                                         cs.math_op == CallSiteSpec::MO_MAX_F || cs.math_op == CallSiteSpec::MO_CLAMP_F);
                    bool static_all_int = preserve_int && (i._arg3 >= 2);
                    if(static_all_int) {
                        for(SQInteger a = 1; a < i._arg3; ++a) {
                            if(F.plan.in_ft[ip][i._arg2 + a] != FT_INT) { static_all_int = false; break; }
                        }
                    }
                    auto finish_math_res = [&](SQObjectType res_ot, LLVMValueRef res_bits) {
                        if(i.op == _OP_TAILCALL) {
                            if(F.parent == nullptr) {
                                store_scalar_slot_fast(out_p, res_ot, res_bits);
                                cleanup_dirty_boxed(F);
                                LLVMBuildRet(b, integer(SQ_JIT_NATIVE_RETURNED));
                            } else {
                                if(F.ret_uval) {
                                    LLVMBuildStore(b, res_bits, F.ret_uval);
                                } else if(F.ret_box_dst) {
                                    store_scalar_slot_fast(F.ret_box_dst, res_ot, res_bits);
                                }
                                cleanup_dirty_boxed(F);
                                LLVMBuildBr(b, F.ret_bb);
                            }
                            terminal = true;
                        } else if(i._arg0 != 255) {
                            emit_store_scalar(ip, i._arg0, res_ot, res_bits);
                        }
                    };
                    if(static_all_int) {
                        LLVMValueRef i0 = load_u(i._arg2 + 1);
                        LLVMValueRef i1 = (i._arg3 >= 3) ? load_u(i._arg2 + 2) : nullptr;
                        LLVMValueRef i2 = (i._arg3 >= 4) ? load_u(i._arg2 + 3) : nullptr;
                        LLVMValueRef ires = i0;
                        switch(cs.math_op) {
                        case CallSiteSpec::MO_ABS_F: {
                            auto neg = LLVMBuildSub(b, integer(0), i0, "ineg");
                            ires = LLVMBuildSelect(b, LLVMBuildICmp(b, LLVMIntSLT, i0, integer(0), "ilt"), neg, i0, "iabs");
                            break;
                        }
                        case CallSiteSpec::MO_MIN_F:
                            ires = LLVMBuildSelect(b, LLVMBuildICmp(b, LLVMIntSLT, i0, i1, "imin"), i0, i1, "minv");
                            break;
                        case CallSiteSpec::MO_MAX_F:
                            ires = LLVMBuildSelect(b, LLVMBuildICmp(b, LLVMIntSGT, i0, i1, "imax"), i0, i1, "maxv");
                            break;
                        case CallSiteSpec::MO_CLAMP_F: ires = sqjit_llvm_clamp(b, i0, i1, i2, true); break;
                        default: break;
                        }
                        finish_math_res(OT_INTEGER, ires);
                        break;
                    }
                    LLVMValueRef any_float = LLVMConstInt(LLVMInt1TypeInContext(c), 0, false);
                    auto load_num_f = [&](SQInteger reg) -> LLVMValueRef {
                        FlowType af = F.plan.in_ft[ip][reg];
                        if(af == FT_FLOAT) {
                            any_float = LLVMConstInt(LLVMInt1TypeInContext(c), 1, false);
                            return LLVMBuildBitCast(b, load_u(reg), real, "mf");
                        }
                        if(af == FT_INT) {
                            return LLVMBuildSIToFP(b, load_u(reg), real, "mi");
                        }
                        auto sp = slot_ptr(F, reg);
                        auto t = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(sp), "mt");
                        auto v = LLVMBuildLoad2(b, word, slot_val_ptr(sp), "mv");
                        auto is_f = LLVMBuildICmp(b, LLVMIntEQ, t, LLVMConstInt(tag_ty, OT_FLOAT, false), "misf");
                        auto is_i = LLVMBuildICmp(b, LLVMIntEQ, t, LLVMConstInt(tag_ty, OT_INTEGER, false), "misi");
                        guard_deopt(F, LLVMBuildOr(b, is_f, is_i, "misn"), deopt_ip);
                        any_float = LLVMBuildOr(b, any_float, is_f, "maf");
                        return LLVMBuildSelect(b, is_f, LLVMBuildBitCast(b, v, real, "mfv"), LLVMBuildSIToFP(b, v, real, "miv"), "mnf");
                    };
                    auto call_d1 = [&](uintptr_t fn_addr, LLVMValueRef a0) -> LLVMValueRef {
                        LLVMTypeRef pt[1] = {real};
                        LLVMTypeRef fty = LLVMFunctionType(real, pt, 1, false);
                        LLVMValueRef args[1] = {a0};
                        return LLVMBuildCall2(b, fty, ptr_const(fn_addr), args, 1, "m1");
                    };
                    auto call_d2 = [&](uintptr_t fn_addr, LLVMValueRef a0, LLVMValueRef a1) -> LLVMValueRef {
                        LLVMTypeRef pt[2] = {real, real};
                        LLVMTypeRef fty = LLVMFunctionType(real, pt, 2, false);
                        LLVMValueRef args[2] = {a0, a1};
                        return LLVMBuildCall2(b, fty, ptr_const(fn_addr), args, 2, "m2");
                    };

                    LLVMValueRef a0 = load_num_f(i._arg2 + 1);
                    LLVMValueRef a1 = (i._arg3 >= 3) ? load_num_f(i._arg2 + 2) : nullptr;
                    LLVMValueRef a2 = (i._arg3 >= 4) ? load_num_f(i._arg2 + 3) : nullptr;
                    if(preserve_int) {
                        guard_deopt(F, any_float, deopt_ip);
                    }

                    if(cs.math_op == CallSiteSpec::MO_ISFINITE) {
                        auto diff = LLVMBuildFSub(b, a0, a0, "fd");
                        auto ok = LLVMBuildFCmp(b, LLVMRealOEQ, diff, LLVMConstReal(real, 0.0), "isfin");
                        finish_math_res(OT_BOOL, LLVMBuildZExt(b, ok, word, "fb"));
                    } else if(cs.math_op == CallSiteSpec::MO_ISNAN) {
                        auto ok = LLVMBuildFCmp(b, LLVMRealUNO, a0, a0, "isnan");
                        finish_math_res(OT_BOOL, LLVMBuildZExt(b, ok, word, "fb"));
                    } else {
                        LLVMValueRef res = a0;
                        switch(cs.math_op) {
                        case CallSiteSpec::MO_SQRT:    res = call_d1((uintptr_t)&gen_math_sqrt, a0); break;
                        case CallSiteSpec::MO_SIN:     res = call_d1((uintptr_t)&gen_math_sin, a0); break;
                        case CallSiteSpec::MO_COS:     res = call_d1((uintptr_t)&gen_math_cos, a0); break;
                        case CallSiteSpec::MO_TAN:     res = call_d1((uintptr_t)&gen_math_tan, a0); break;
                        case CallSiteSpec::MO_ASIN:    res = call_d1((uintptr_t)&gen_math_asin, a0); break;
                        case CallSiteSpec::MO_ACOS:    res = call_d1((uintptr_t)&gen_math_acos, a0); break;
                        case CallSiteSpec::MO_ATAN:    res = call_d1((uintptr_t)&gen_math_atan, a0); break;
                        case CallSiteSpec::MO_EXP:     res = call_d1((uintptr_t)&gen_math_exp, a0); break;
                        case CallSiteSpec::MO_LOG:     res = call_d1((uintptr_t)&gen_math_log, a0); break;
                        case CallSiteSpec::MO_LOG10:   res = call_d1((uintptr_t)&gen_math_log10, a0); break;
                        case CallSiteSpec::MO_FLOOR:   res = call_d1((uintptr_t)&gen_math_floor, a0); break;
                        case CallSiteSpec::MO_CEIL:    res = call_d1((uintptr_t)&gen_math_ceil, a0); break;
                        case CallSiteSpec::MO_FABS:
                        case CallSiteSpec::MO_ABS_F:   res = call_d1((uintptr_t)&gen_math_fabs, a0); break;
                        case CallSiteSpec::MO_TANH:    res = call_d1((uintptr_t)&gen_math_tanh, a0); break;
                        case CallSiteSpec::MO_DEG2RAD: res = LLVMBuildFMul(b, a0, LLVMConstReal(real, 3.14159265358979323846 / 180.0), "d2r"); break;
                        case CallSiteSpec::MO_RAD2DEG: res = LLVMBuildFMul(b, a0, LLVMConstReal(real, 180.0 / 3.14159265358979323846), "r2d"); break;
                        case CallSiteSpec::MO_ATAN2:   res = call_d2((uintptr_t)&gen_math_atan2, a0, a1); break;
                        case CallSiteSpec::MO_POW:     res = call_d2((uintptr_t)&gen_math_pow, a0, a1); break;
                        case CallSiteSpec::MO_HYPOT:   res = call_d2((uintptr_t)&gen_math_hypot, a0, a1); break;
                        case CallSiteSpec::MO_MIN_F:   res = sqjit_llvm_extreme(b, true, a0, a1); break;
                        case CallSiteSpec::MO_MAX_F:   res = sqjit_llvm_extreme(b, false, a0, a1); break;
                        case CallSiteSpec::MO_CLAMP_F: res = sqjit_llvm_clamp(b, a0, a1, a2, false); break;
                        case CallSiteSpec::MO_LERP:
                            res = LLVMBuildFAdd(b, a0, LLVMBuildFMul(b, LLVMBuildFSub(b, a1, a0, "ld"), a2, "lm"), "lr");
                            break;
                        default: break;
                        }
                        finish_math_res(OT_FLOAT, LLVMBuildBitCast(b, res, word, "mres"));
                    }
                    break;
                }
                if(cs.kind == CallSiteSpec::CS_CLASS_CONSTRUCT) {
                    SQClass *cls = cs.targets[0].first;
                    SQClosure *ctor = cs.targets[0].second;
                    SQFunctionProto *cfp = ctor->_function;
                    SQInteger deopt_ip = (cs.prep_ip >= 0) ? cs.prep_ip : ip;
                    emit_epoch_check(F, deopt_ip, true);
                    if(cs.prep_ip >= 0 && cs.math_recv_cls) {
                        if(cs.recv_reg >= 0 && cs.recv_reg < (SQInteger)F.vinst.size() && F.vinst[cs.recv_reg]) {
                            if(F.vinst[cs.recv_reg]->cls != cs.math_recv_cls) {
                                guard_deopt(F, LLVMConstInt(LLVMInt1TypeInContext(c), 0, false), deopt_ip);
                            }
                        } else if(cs.recv_reg >= 0 && cs.recv_reg < (SQInteger)F.known_inst_cls.size() &&
                                  F.known_inst_cls[cs.recv_reg] == cs.math_recv_cls) {
                            // Already guarded OT_INSTANCE of cs.math_recv_cls!
                        } else {
                            auto rsp = slot_ptr(F, cs.recv_reg);
                            auto rt = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(rsp), "crt");
                            guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, rt, LLVMConstInt(tag_ty, OT_INSTANCE, false), "cris"), deopt_ip);
                            auto rinst = LLVMBuildLoad2(b, pointer, slot_val_ptr(rsp), "cri");
                            auto rcls = LLVMBuildLoad2(b, pointer, byte_gep(rinst, (SQInteger)offsetof(SQInstance, _class), "crcp"), "crcls");
                            guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, rcls, ptr_const((uintptr_t)cs.math_recv_cls), "crcm"), deopt_ip);
                            set_known_inst(F, cs.recv_reg, cs.math_recv_cls, rinst);
                        }
                    } else {
                        auto fsp = slot_ptr(F, i._arg1);
                        auto ft = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(fsp), "clst");
                        auto fv = LLVMBuildLoad2(b, pointer, slot_val_ptr(fsp), "clsv");
                        guard_deopt(F, LLVMBuildAnd(b,
                            LLVMBuildICmp(b, LLVMIntEQ, ft, LLVMConstInt(tag_ty, OT_CLASS, false), "iscls"),
                            LLVMBuildICmp(b, LLVMIntEQ, fv, ptr_const((uintptr_t)cls), "clsm"), "clsok"), ip);
                    }

                    bool ctor_tail_done = false;
                    if(try_emit_inline_ctor(ip, i, cls, ctor, deopt_ip, ctor_tail_done)) {
                        if(ctor_tail_done) terminal = true;
                        break;
                    }
                    if(F.parent != nullptr) {
                        LLVMBuildBr(b, get_deopt_site(F, deopt_ip));
                        terminal = true;
                        break;
                    }
                    // Non-inlined constructor fallback: allocate inst_p, place into arg2 and run emit_fast_direct_call.
                    guard_script_call(F, deopt_ip, cfp);
                    auto inst_p = helper_call((uintptr_t)&gen_alloc_inst, pointer, {ptr_const((uintptr_t)cls)});
                    bool need_result = (i.op == _OP_TAILCALL) || (i._arg0 != 255);
                    clear_vinst(F, i._arg2);
                    mark_dirty(F, i._arg2, true);
                    auto this_sp = slot_ptr(F, i._arg2);
                    null_slot_fast(this_sp);
                    auto ref_p = byte_gep(inst_p, (SQInteger)offsetof(SQRefCounted, _uiRef), "irp");
                    auto ref_v = LLVMBuildLoad2(b, word, ref_p, "irv");
                    SQInteger add_refs = need_result ? 2 : 1;
                    LLVMBuildStore(b, LLVMBuildAdd(b, ref_v, integer(add_refs), "irv1"), ref_p);
                    LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_INSTANCE, false), slot_type_ptr(this_sp));
                    LLVMBuildStore(b, inst_p, slot_val_ptr(this_sp));

                    for(SQInteger a = 1; a < i._arg3; ++a) {
                        FlowType af = F.plan.in_ft[ip][i._arg2 + a];
                        materialize_slot(F, i._arg2 + a, af);
                        if(!is_unboxed(af)) mark_dirty(F, i._arg2 + a, true);
                    }
                    // Ensure frame prologue checks stack space for default params past S!
                    if(F.slot_offset + i._arg2 + cfp->_nparameters > max_needed_slots) {
                        max_needed_slots = F.slot_offset + i._arg2 + cfp->_nparameters;
                    }
                    // Fill missing default params directly into stack[arg2 + a]
                    SQInteger first_def = cfp->_nparameters - cfp->_ndefaultparams;
                    for(SQInteger a = i._arg3; a < cfp->_nparameters; ++a) {
                        if(i._arg2 + a < S) mark_dirty(F, i._arg2 + a, true);
                        copy_slot_fast(raw_slot_ptr(F.slot_offset + i._arg2 + a), ptr_const((uintptr_t)&ctor->_defaultparams[a - first_def]));
                    }
                    auto newbase = LLVMBuildAdd(b, frame_sbase_i64(F), integer(i._arg2), "nb");
                    LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_NULL, false), slot_type_ptr(call_res_alloca));
                    LLVMBuildStore(b, integer(0), slot_val_ptr(call_res_alloca));
                    emit_fast_direct_call(F, ip, ptr_const((uintptr_t)ctor), newbase, cfp->_nparameters, true, cfp,
                                          need_result ? inst_p : nullptr);
                    for(SQInteger a = i._arg3; a < cfp->_nparameters; ++a) {
                        if(i._arg2 + a >= S) null_slot_fast(raw_slot_ptr(F.slot_offset + i._arg2 + a));
                    }
                    null_slot_fast(call_res_alloca);
                    if(i.op == _OP_TAILCALL) {
                        if(F.parent == nullptr) {
                            null_slot_fast(out_p);
                            LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_INSTANCE, false), slot_type_ptr(out_p));
                            LLVMBuildStore(b, inst_p, slot_val_ptr(out_p));
                            cleanup_dirty_boxed(F);
                            LLVMBuildRet(b, integer(SQ_JIT_NATIVE_RETURNED));
                        } else {
                            if(F.ret_box_dst) {
                                null_slot_fast(F.ret_box_dst);
                                LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_INSTANCE, false), slot_type_ptr(F.ret_box_dst));
                                LLVMBuildStore(b, inst_p, slot_val_ptr(F.ret_box_dst));
                            } else {
                                helper_call((uintptr_t)&gen_release_ref, void_ty, {inst_p});
                            }
                            cleanup_dirty_boxed(F);
                            LLVMBuildBr(b, F.ret_bb);
                        }
                        terminal = true;
                        break;
                    }
                    if(i._arg0 != 255) {
                        mark_dirty(F, i._arg0);
                        auto dst_sp = slot_ptr(F, i._arg0);
                        null_slot_fast(dst_sp);
                        LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_INSTANCE, false), slot_type_ptr(dst_sp));
                        LLVMBuildStore(b, inst_p, slot_val_ptr(dst_sp));
                    }
                    SQInteger next_ip = ip + 1 < N ? ip + 1 : ip;
                    emit_epoch_check(F, next_ip);
                    break;
                }
                if(cs.kind == CallSiteSpec::CS_CLOSURE_PROTO_DIRECT) {
                    auto fsp = slot_ptr(F, i._arg1);
                    guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(fsp), "ct"),
                                                 LLVMConstInt(tag_ty, OT_CLOSURE, false), "isclo"), ip);
                    auto cptr = LLVMBuildLoad2(b, pointer, slot_val_ptr(fsp), "cptr");
                    auto fpp = LLVMBuildLoad2(b, pointer, byte_gep(cptr, (SQInteger)offsetof(SQClosure, _function), "fpp"), "fp");
                    auto envp = LLVMBuildLoad2(b, pointer, byte_gep(cptr, (SQInteger)offsetof(SQClosure, _env), "ep"), "env");
                    guard_deopt(F, LLVMBuildAnd(b,
                        LLVMBuildICmp(b, LLVMIntEQ, fpp, ptr_const((uintptr_t)cs.target_proto), "pm"),
                        LLVMBuildICmp(b, LLVMIntEQ, envp, LLVMConstNull(pointer), "ne"), "cpok"), ip);
                    bool tail_done = false;
                    if(try_emit_inline(ip, i, cs.target_proto, cptr, cs.sample_closure, -1, ip, tail_done)) {
                        if(tail_done) terminal = true;
                        break;
                    }
                    if(F.parent != nullptr) {
                        LLVMBuildBr(b, get_deopt_site(F, ip));
                        terminal = true;
                        break;
                    }
                    // Not inlined -> inline fast direct call!
                    guard_script_call(F, ip, cs.target_proto);
                    for(SQInteger a = 0; a < i._arg3; ++a) {
                        materialize_slot(F, i._arg2 + a, F.plan.in_ft[ip][i._arg2 + a]);
                        mark_dirty(F, i._arg2 + a);
                    }
                    if(i._arg3 < cs.target_proto->_nparameters) {
                        if(F.slot_offset + i._arg2 + cs.target_proto->_nparameters > max_needed_slots)
                            max_needed_slots = F.slot_offset + i._arg2 + cs.target_proto->_nparameters;
                        SQInteger fdef = cs.target_proto->_nparameters - cs.target_proto->_ndefaultparams;
                        auto def_arr = LLVMBuildLoad2(b, pointer, byte_gep(cptr, (SQInteger)offsetof(SQClosure, _defaultparams), "cdfp"), "cdf");
                        for(SQInteger a = i._arg3; a < cs.target_proto->_nparameters; ++a) {
                            if(i._arg2 + a < S) mark_dirty(F, i._arg2 + a, true);
                            copy_slot_fast(raw_slot_ptr(F.slot_offset + i._arg2 + a),
                                           byte_gep(def_arr, (a - fdef) * (SQInteger)sizeof(SQObjectPtr), "cdsp"));
                        }
                    }
                    auto newbase = LLVMBuildAdd(b, frame_sbase_i64(F), integer(i._arg2), "nb");
                    LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_NULL, false), slot_type_ptr(call_res_alloca));
                    LLVMBuildStore(b, integer(0), slot_val_ptr(call_res_alloca));
                    SQInteger dc_dst = (i.op == _OP_TAILCALL || i._arg0 == 255) ? -1 : (SQInteger)i._arg0;
                    emit_fast_direct_call(F, ip, cptr, newbase, cs.target_proto->_nparameters, true, cs.target_proto, nullptr, dc_dst);
                    for(SQInteger a = i._arg3; a < cs.target_proto->_nparameters; ++a) {
                        if(i._arg2 + a >= S) null_slot_fast(raw_slot_ptr(F.slot_offset + i._arg2 + a));
                    }
                    SQInteger next_ip = ip + 1 < N ? ip + 1 : ip;
                    if(i.op == _OP_TAILCALL) {
                        copy_slot_fast(out_p, call_res_alloca);
                        null_slot_fast(call_res_alloca);
                        cleanup_dirty_boxed(F);
                        LLVMBuildRet(b, integer(SQ_JIT_NATIVE_RETURNED));
                        terminal = true;
                    } else if(i._arg0 != 255) {
                        if(is_unboxed(F.plan.out_ft[ip][i._arg0])) {
                            auto rt = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(call_res_alloca), "crt");
                            auto rv = LLVMBuildLoad2(b, word, slot_val_ptr(call_res_alloca), "crv");
                            auto ok_t = LLVMBuildICmp(b, LLVMIntEQ, rt, LLVMConstInt(tag_ty, sq_type_of_ft(F.plan.out_ft[ip][i._arg0]), false), "crtok");
                            auto ok_bb = LLVMAppendBasicBlockInContext(c, fn, "crok");
                            auto bad_bb = LLVMAppendBasicBlockInContext(c, fn, "crbad");
                            LLVMBuildCondBr(b, ok_t, ok_bb, bad_bb);
                            LLVMPositionBuilderAtEnd(b, bad_bb);
                            copy_slot_fast(slot_ptr(F, i._arg0), call_res_alloca);
                            null_slot_fast(call_res_alloca);
                            emit_materialize_vinsts_cold(F, next_ip);
                            emit_deopt_sequence(F, next_ip, true, i._arg0);
                            LLVMPositionBuilderAtEnd(b, ok_bb);
                            store_u_at(ip, i._arg0, rv);
                        } else {
                            clear_vinst(F, i._arg0);
                            mark_dirty(F, i._arg0);
                            copy_slot_fast(slot_ptr(F, i._arg0), call_res_alloca);
                            null_slot_fast(call_res_alloca);
                        }
                        emit_epoch_check(F, next_ip);
                    } else {
                        null_slot_fast(call_res_alloca);
                        emit_epoch_check(F, next_ip);
                    }
                    break;
                }
                if(cs.kind == CallSiteSpec::CS_METHOD_DIRECT) {
                    SQInteger m_deopt_ip = (cs.prep_ip >= 0) ? cs.prep_ip : ip;
                    if(cs.recv_reg >= 0 && cs.recv_reg < (SQInteger)F.vinst.size() && F.vinst[cs.recv_reg]) {
                        VInst *rvi = F.vinst[cs.recv_reg];
                        for(size_t k = 0; k < cs.targets.size(); ++k) {
                            if(cs.targets[k].first == rvi->cls) {
                                SQClosure *tclo = cs.targets[k].second;
                                bool tail_done = false;
                                if(try_emit_inline(ip, i, tclo->_function, ptr_const((uintptr_t)tclo), tclo, cs.recv_reg, m_deopt_ip, tail_done)) {
                                    if(tail_done) terminal = true;
                                    goto method_direct_done;
                                }
                                break;
                            }
                        }
                    }
                    if(cs.recv_reg >= 0 && cs.recv_reg < (SQInteger)F.known_inst_cls.size() && F.known_inst_cls[cs.recv_reg]) {
                        SQClass *kcls = F.known_inst_cls[cs.recv_reg];
                        for(size_t k = 0; k < cs.targets.size(); ++k) {
                            if(cs.targets[k].first == kcls) {
                                SQClosure *tclo = cs.targets[k].second;
                                bool tail_done = false;
                                if(try_emit_inline(ip, i, tclo->_function, ptr_const((uintptr_t)tclo), tclo, cs.recv_reg, m_deopt_ip, tail_done)) {
                                    if(tail_done) terminal = true;
                                    goto method_direct_done;
                                }
                                break;
                            }
                        }
                    }
                    {
                    // If polymorphic (multiple targets), materialize any active VInsts before branching across targets.
                    if(cs.targets.size() > 1) {
                        for(SQInteger r = 0; r < (SQInteger)F.vinst.size(); ++r) {
                            if(F.vinst[r]) materialize_vinst(F, F.vinst[r]);
                        }
                    }
                    auto rsp = slot_ptr(F, cs.recv_reg);
                    guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(rsp), "rt"),
                                                 LLVMConstInt(tag_ty, OT_INSTANCE, false), "is_inst"), cs.prep_ip);
                    auto inst_p = LLVMBuildLoad2(b, pointer, slot_val_ptr(rsp), "inst");
                    auto cls_p = LLVMBuildLoad2(b, pointer, byte_gep(inst_p, (SQInteger)offsetof(SQInstance, _class), "cp"), "cls");

                    auto done_bb = LLVMAppendBasicBlockInContext(c, fn, "mcd");
                    bool all_tail_terminated = true;
                    SQInteger next_ip = ip + 1 < N ? ip + 1 : ip;

                    for(size_t k = 0; k < cs.targets.size(); ++k) {
                        SQClass *tcls = cs.targets[k].first;
                        SQClosure *tclo = cs.targets[k].second;
                        auto hit_bb = LLVMAppendBasicBlockInContext(c, fn, "mch");
                        auto miss_bb = (k + 1 < cs.targets.size()) ? LLVMAppendBasicBlockInContext(c, fn, "mcm") : get_deopt_site(F, cs.prep_ip);
                        LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, cls_p, ptr_const((uintptr_t)tcls), "cm"), hit_bb, miss_bb);
                        LLVMPositionBuilderAtEnd(b, hit_bb);
                        if(cs.targets.size() == 1) {
                            set_known_inst(F, cs.recv_reg, tcls, inst_p);
                        }

                        bool tail_done = false;
                        if(try_emit_inline(ip, i, tclo->_function, ptr_const((uintptr_t)tclo), tclo, cs.recv_reg, m_deopt_ip, tail_done,
                                           nullptr, -1, false, cs.targets.size() == 1)) {
                            if(!tail_done) {
                                all_tail_terminated = false;
                                LLVMBuildBr(b, done_bb);
                            }
                        } else if(F.parent != nullptr) {
                            LLVMBuildBr(b, get_deopt_site(F, m_deopt_ip));
                        } else {
                            // Non-inlined method target (e.g. recursive update_world or Add/Sub/Mul::eval) -> INLINE FAST DIRECT CALL!
                            guard_script_call(F, m_deopt_ip, tclo->_function);
                            clear_vinst(F, i._arg2);
                            mark_dirty(F, i._arg2, true);
                            copy_slot_fast(slot_ptr(F, i._arg2), rsp);
                            for(SQInteger a = 1; a < i._arg3; ++a) {
                                FlowType af = F.plan.in_ft[ip][i._arg2 + a];
                                materialize_slot(F, i._arg2 + a, af);
                                if(!is_unboxed(af)) mark_dirty(F, i._arg2 + a, true);
                            }
                            if(i._arg3 < tclo->_function->_nparameters) {
                                if(F.slot_offset + i._arg2 + tclo->_function->_nparameters > max_needed_slots)
                                    max_needed_slots = F.slot_offset + i._arg2 + tclo->_function->_nparameters;
                                SQInteger fdef = tclo->_function->_nparameters - tclo->_function->_ndefaultparams;
                                for(SQInteger a = i._arg3; a < tclo->_function->_nparameters; ++a) {
                                    if(i._arg2 + a < S) mark_dirty(F, i._arg2 + a, true);
                                    copy_slot_fast(raw_slot_ptr(F.slot_offset + i._arg2 + a),
                                                   ptr_const((uintptr_t)&tclo->_defaultparams[a - fdef]));
                                }
                            }
                            auto newbase = LLVMBuildAdd(b, frame_sbase_i64(F), integer(i._arg2), "nb");
                            LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_NULL, false), slot_type_ptr(call_res_alloca));
                            LLVMBuildStore(b, integer(0), slot_val_ptr(call_res_alloca));
                            SQInteger dc_dst = (i.op == _OP_TAILCALL || i._arg0 == 255) ? -1 : (SQInteger)i._arg0;
                            emit_fast_direct_call(F, ip, ptr_const((uintptr_t)tclo), newbase, tclo->_function->_nparameters, true, tclo->_function, nullptr, dc_dst);
                            for(SQInteger a = i._arg3; a < tclo->_function->_nparameters; ++a) {
                                if(i._arg2 + a >= S) null_slot_fast(raw_slot_ptr(F.slot_offset + i._arg2 + a));
                            }
                            if(i.op == _OP_TAILCALL) {
                                if(F.parent == nullptr) {
                                    copy_slot_fast(out_p, call_res_alloca);
                                    null_slot_fast(call_res_alloca);
                                    cleanup_dirty_boxed(F);
                                    LLVMBuildRet(b, integer(SQ_JIT_NATIVE_RETURNED));
                                } else {
                                    if(F.ret_box_dst) {
                                        copy_slot_fast(F.ret_box_dst, call_res_alloca);
                                    }
                                    null_slot_fast(call_res_alloca);
                                    cleanup_dirty_boxed(F);
                                    LLVMBuildBr(b, F.ret_bb);
                                }
                            } else {
                                all_tail_terminated = false;
                                if(i._arg0 != 255) {
                                    if(is_unboxed(F.plan.out_ft[ip][i._arg0])) {
                                        auto rt = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(call_res_alloca), "crt");
                                        auto rv = LLVMBuildLoad2(b, word, slot_val_ptr(call_res_alloca), "crv");
                                        auto ok_t = LLVMBuildICmp(b, LLVMIntEQ, rt, LLVMConstInt(tag_ty, sq_type_of_ft(F.plan.out_ft[ip][i._arg0]), false), "crtok");
                                        auto ok_bb = LLVMAppendBasicBlockInContext(c, fn, "crok");
                                        auto bad_bb = LLVMAppendBasicBlockInContext(c, fn, "crbad");
                                        LLVMBuildCondBr(b, ok_t, ok_bb, bad_bb);
                                        LLVMPositionBuilderAtEnd(b, bad_bb);
                                        copy_slot_fast(slot_ptr(F, i._arg0), call_res_alloca);
                                        null_slot_fast(call_res_alloca);
                                        emit_materialize_vinsts_cold(F, next_ip);
                                        emit_deopt_sequence(F, next_ip, true, i._arg0);
                                        LLVMPositionBuilderAtEnd(b, ok_bb);
                                        store_u_at(ip, i._arg0, rv);
                                    } else {
                                        clear_vinst(F, i._arg0);
                                        mark_dirty(F, i._arg0);
                                        copy_slot_fast(slot_ptr(F, i._arg0), call_res_alloca);
                                        null_slot_fast(call_res_alloca);
                                    }
                                } else {
                                    null_slot_fast(call_res_alloca);
                                }
                                emit_epoch_check(F, next_ip);
                                LLVMBuildBr(b, done_bb);
                            }
                        }
                        if(k + 1 < cs.targets.size()) LLVMPositionBuilderAtEnd(b, miss_bb);
                    }
                    if(i.op == _OP_TAILCALL && all_tail_terminated) {
                        LLVMDeleteBasicBlock(done_bb);
                        terminal = true;
                    } else {
                        LLVMPositionBuilderAtEnd(b, done_bb);
                    }
                    }
                    method_direct_done:
                    break;
                }
                // Inside an inlined frame, an unspecialized/cold call site must deopt to interpreter
                // (never call gen_call_general / emit_fast_direct_call above vm->_top!).
                if(F.parent != nullptr) {
                    LLVMBuildBr(b, get_deopt_site(F, ip));
                    terminal = true;
                    break;
                }
                // General / megamorphic call (e.g. step_fn(state, i) in run_persist_int_loop, constructors, natives)!
                // Fast inline branch when runtime callee is OT_CLOSURE -> emit_fast_direct_call!
                for(SQInteger a = 0; a < i._arg3; ++a) {
                    FlowType af = F.plan.in_ft[ip][i._arg2 + a];
                    materialize_slot(F, i._arg2 + a, af);
                    if(!is_unboxed(af)) mark_dirty(F, i._arg2 + a, true);
                }
                materialize_slot(F, i._arg1, F.plan.in_ft[ip][i._arg1]);
                SQInteger next_ip = ip + 1 < N ? ip + 1 : ip;
                auto fsp = slot_ptr(F, i._arg1);
                auto ft = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(fsp), "cft");
                guard_dynamic_call(F, ip, fsp, ft);
                auto clo_bb = LLVMAppendBasicBlockInContext(c, fn, "gc_clo");
                auto oth_bb = LLVMAppendBasicBlockInContext(c, fn, "gc_oth");
                auto gdone_bb = LLVMAppendBasicBlockInContext(c, fn, "gc_done");
                LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, ft, LLVMConstInt(tag_ty, OT_CLOSURE, false), "isclo"), clo_bb, oth_bb);

                // Fast megamorphic closure branch!
                LLVMPositionBuilderAtEnd(b, clo_bb);
                auto cptr = LLVMBuildLoad2(b, pointer, slot_val_ptr(fsp), "cptr");
                auto newbase = LLVMBuildAdd(b, frame_sbase_i64(F), integer(i._arg2), "nb");
                LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_NULL, false), slot_type_ptr(call_res_alloca));
                LLVMBuildStore(b, integer(0), slot_val_ptr(call_res_alloca));
                SQInteger dc_dst = (i.op == _OP_TAILCALL || i._arg0 == 255) ? -1 : (SQInteger)i._arg0;
                emit_fast_direct_call(F, ip, cptr, newbase, i._arg3, false, nullptr, nullptr, dc_dst);
                if(i.op == _OP_TAILCALL) {
                    copy_slot_fast(out_p, call_res_alloca);
                    null_slot_fast(call_res_alloca);
                    cleanup_dirty_boxed(F);
                    LLVMBuildRet(b, integer(SQ_JIT_NATIVE_RETURNED));
                } else {
                    if(i._arg0 != 255) {
                        mark_dirty(F, i._arg0);
                        copy_slot_fast(slot_ptr(F, i._arg0), call_res_alloca);
                    }
                    null_slot_fast(call_res_alloca);
                    LLVMBuildBr(b, gdone_bb);
                }

                // General non-closure branch (natives, constructors, MT_CALL)
                LLVMPositionBuilderAtEnd(b, oth_bb);
                LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_NULL, false), slot_type_ptr(call_res_alloca));
                LLVMBuildStore(b, integer(0), slot_val_ptr(call_res_alloca));
                SQInteger call_dst = (i.op == _OP_TAILCALL) ? i._arg2 : (SQInteger)i._arg0;
                auto gok = helper_call((uintptr_t)&gen_call_general, word,
                                       {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(call_dst),
                                        integer(i._arg1), integer(i._arg2), integer(i._arg3), call_res_alloca});
                reload_svals();
                check_err(gok);
                epoch_dirty = true;
                // Check for coroutine suspend (gok == 2) or native sq_tailcall (gok == 3)
                auto is_norm = LLVMBuildICmp(b, LLVMIntEQ, gok, integer(1), "gnorm");
                auto gspecial_bb = LLVMAppendBasicBlockInContext(c, fn, "gsp");
                auto gcont_bb = LLVMAppendBasicBlockInContext(c, fn, "gct");
                LLVMBuildCondBr(b, is_norm, gcont_bb, gspecial_bb);
                LLVMPositionBuilderAtEnd(b, gspecial_bb);
                auto is_susp = LLVMBuildICmp(b, LLVMIntEQ, gok, integer(2), "gsusp");
                auto gsusp_bb = LLVMAppendBasicBlockInContext(c, fn, "gsus");
                auto gtail_bb = LLVMAppendBasicBlockInContext(c, fn, "gtl");
                LLVMBuildCondBr(b, is_susp, gsusp_bb, gtail_bb);
                LLVMPositionBuilderAtEnd(b, gsusp_bb);
                if(i.op != _OP_TAILCALL) {
                    emit_materialize_vinsts_cold(F, next_ip);
                    materialize_live_at(F, next_ip, F.plan.out_ft[ip], call_dst);
                }
                copy_slot_fast(out_p, call_res_alloca);
                null_slot_fast(call_res_alloca);
                LLVMBuildRet(b, integer(SQ_JIT_NATIVE_SUSPENDED));
                LLVMPositionBuilderAtEnd(b, gtail_bb);
                helper_call((uintptr_t)&gen_assign_scalar, void_ty, {out_p, integer(OT_INTEGER), integer(-2)});
                LLVMBuildRet(b, integer(SQ_JIT_NATIVE_SIDE_EXIT));
                LLVMPositionBuilderAtEnd(b, gcont_bb);
                if(i.op == _OP_TAILCALL) {
                    copy_slot_fast(out_p, slot_ptr(F, call_dst));
                    cleanup_dirty_boxed(F);
                    LLVMBuildRet(b, integer(SQ_JIT_NATIVE_RETURNED));
                } else {
                    if(i._arg0 != 255) mark_dirty(F, i._arg0);
                    LLVMBuildBr(b, gdone_bb);
                }

                if(i.op == _OP_TAILCALL) {
                    LLVMDeleteBasicBlock(gdone_bb);
                    terminal = true;
                } else {
                    LLVMPositionBuilderAtEnd(b, gdone_bb);
                    if(i._arg0 != 255 && is_unboxed(F.plan.out_ft[ip][i._arg0])) {
                        auto sp = slot_ptr(F, i._arg0);
                        guard_post_unbox(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(sp), "crt"),
                                                          LLVMConstInt(tag_ty, sq_type_of_ft(F.plan.out_ft[ip][i._arg0]), false), "crtok"), ip, i._arg0);
                        store_u(i._arg0, LLVMBuildLoad2(b, word, slot_val_ptr(sp), "crv"));
                    }
                    emit_epoch_check(F, next_ip);
                }
                break;
            }
            case _OP_COMPARITH: {
                SQInteger self_reg = (SQInteger)(((SQUnsignedInteger)i._arg1 & 0xFFFF0000u) >> 16);
                SQInteger rhs_reg = (SQInteger)((SQUnsignedInteger)i._arg1 & 0x0000FFFFu);
                SQInteger key_reg = i._arg2;
                SQInteger opch = i._arg3;
                if(!F.plan.member_shapes[ip].empty() && (opch == '+' || opch == '-' || opch == '*' || opch == '/')) {
                    FlowType rft = F.plan.in_ft[ip][rhs_reg];
                    if(self_reg < (SQInteger)F.vinst.size() && F.vinst[self_reg] && (rft == FT_FLOAT || rft == FT_INT)) {
                        VInst *vi = F.vinst[self_reg];
                        for(const auto &ps : F.plan.member_shapes[ip]) {
                            if(ps.cls == vi->cls) {
                                auto ft = LLVMBuildLoad2(b, tag_ty, vi->field_tag[ps.field_idx], "vcft");
                                auto fv = LLVMBuildLoad2(b, word, vi->field_val[ps.field_idx], "vcfv");
                                auto lf_is_f = LLVMBuildICmp(b, LLVMIntEQ, ft, LLVMConstInt(tag_ty, OT_FLOAT, false), "vclf");
                                auto lf_is_i = LLVMBuildICmp(b, LLVMIntEQ, ft, LLVMConstInt(tag_ty, OT_INTEGER, false), "vcli");
                                guard_deopt(F, LLVMBuildOr(b, lf_is_f, lf_is_i, "vcln"), ip);
                                auto rf_is_f = LLVMConstInt(LLVMInt1TypeInContext(c), rft == FT_FLOAT ? 1 : 0, false);
                                auto rv_i64 = load_u(rhs_reg);
                                auto any_f = LLVMBuildOr(b, lf_is_f, rf_is_f, "vcaf");
                                if(opch == '/') guard_deopt(F, any_f, ip);
                                auto fl = LLVMBuildSelect(b, lf_is_f, LLVMBuildBitCast(b, fv, real, "vcflv"), LLVMBuildSIToFP(b, fv, real, "vcfiv"), "vcfl");
                                auto fr = (rft == FT_FLOAT) ? LLVMBuildBitCast(b, rv_i64, real, "vcfr") : LLVMBuildSIToFP(b, rv_i64, real, "vcfr");
                                LLVMValueRef fres = (opch == '+') ? LLVMBuildFAdd(b, fl, fr, "vcfa")
                                                  : (opch == '-') ? LLVMBuildFSub(b, fl, fr, "vcfs")
                                                  : (opch == '*') ? LLVMBuildFMul(b, fl, fr, "vcfm")
                                                                  : LLVMBuildFDiv(b, fl, fr, "vcfd");
                                auto fbits = LLVMBuildBitCast(b, fres, word, "vcfb");
                                LLVMValueRef ires = (opch == '+') ? LLVMBuildAdd(b, fv, rv_i64, "vcia")
                                                  : (opch == '-') ? LLVMBuildSub(b, fv, rv_i64, "vcis")
                                                                  : LLVMBuildMul(b, fv, rv_i64, "vcim");
                                auto res_t = LLVMBuildSelect(b, any_f, LLVMConstInt(tag_ty, OT_FLOAT, false), LLVMConstInt(tag_ty, OT_INTEGER, false), "vcat");
                                auto res_v = LLVMBuildSelect(b, any_f, fbits, ires, "vcav");
                                LLVMBuildStore(b, res_t, vi->field_tag[ps.field_idx]);
                                LLVMBuildStore(b, res_v, vi->field_val[ps.field_idx]);
                                if(i._arg0 != 255) {
                                    clear_vinst(F, i._arg0);
                                    mark_dirty(F, i._arg0);
                                    auto dsp = slot_ptr(F, i._arg0);
                                    null_slot_fast(dsp);
                                    LLVMBuildStore(b, res_t, slot_type_ptr(dsp));
                                    LLVMBuildStore(b, res_v, slot_val_ptr(dsp));
                                }
                                goto comparith_done;
                            }
                        }
                    }
                    {
                    auto emit_field_comparith = [&](LLVMValueRef inst_p, SQInteger field_idx) {
                        auto fsp = byte_gep(inst_p, (SQInteger)offsetof(SQInstance, _values) + field_idx * (SQInteger)sizeof(SQObjectPtr), "cfsp");
                        auto ft = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(fsp), "cft");
                        auto fv = LLVMBuildLoad2(b, word, slot_val_ptr(fsp), "cfv");
                        auto lf_is_f = LLVMBuildICmp(b, LLVMIntEQ, ft, LLVMConstInt(tag_ty, OT_FLOAT, false), "clf");
                        auto lf_is_i = LLVMBuildICmp(b, LLVMIntEQ, ft, LLVMConstInt(tag_ty, OT_INTEGER, false), "cli");
                        guard_deopt(F, LLVMBuildOr(b, lf_is_f, lf_is_i, "cln"), ip);
                        LLVMValueRef rf_is_f, rv_i64;
                        if(rft == FT_FLOAT) {
                            rf_is_f = LLVMConstInt(LLVMInt1TypeInContext(c), 1, false);
                            rv_i64 = load_u(rhs_reg);
                        } else if(rft == FT_INT) {
                            rf_is_f = LLVMConstInt(LLVMInt1TypeInContext(c), 0, false);
                            rv_i64 = load_u(rhs_reg);
                        } else {
                            auto rsp2 = slot_ptr(F, rhs_reg);
                            auto rt2 = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(rsp2), "crt2");
                            rv_i64 = LLVMBuildLoad2(b, word, slot_val_ptr(rsp2), "crv2");
                            rf_is_f = LLVMBuildICmp(b, LLVMIntEQ, rt2, LLVMConstInt(tag_ty, OT_FLOAT, false), "crf");
                            auto rf_is_i = LLVMBuildICmp(b, LLVMIntEQ, rt2, LLVMConstInt(tag_ty, OT_INTEGER, false), "cri");
                            guard_deopt(F, LLVMBuildOr(b, rf_is_f, rf_is_i, "crn"), ip);
                        }
                        auto any_f = LLVMBuildOr(b, lf_is_f, rf_is_f, "caf");
                        if(opch == '/') guard_deopt(F, any_f, ip);
                        auto fl_bb = LLVMAppendBasicBlockInContext(c, fn, "ca_fl");
                        auto in_bb = LLVMAppendBasicBlockInContext(c, fn, "ca_in");
                        auto ca_done = LLVMAppendBasicBlockInContext(c, fn, "ca_dn");
                        LLVMBuildCondBr(b, any_f, fl_bb, in_bb);

                        LLVMPositionBuilderAtEnd(b, fl_bb);
                        auto fl = LLVMBuildSelect(b, lf_is_f, LLVMBuildBitCast(b, fv, real, "cflv"), LLVMBuildSIToFP(b, fv, real, "cfiv"), "cfl");
                        auto fr = LLVMBuildSelect(b, rf_is_f, LLVMBuildBitCast(b, rv_i64, real, "cfrv"), LLVMBuildSIToFP(b, rv_i64, real, "cfriv"), "cfr");
                        LLVMValueRef fres = (opch == '+') ? LLVMBuildFAdd(b, fl, fr, "cfa")
                                          : (opch == '-') ? LLVMBuildFSub(b, fl, fr, "cfs")
                                          : (opch == '*') ? LLVMBuildFMul(b, fl, fr, "cfm")
                                                          : LLVMBuildFDiv(b, fl, fr, "cfd");
                        auto fbits = LLVMBuildBitCast(b, fres, word, "cfb");
                        LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_FLOAT, false), slot_type_ptr(fsp));
                        LLVMBuildStore(b, fbits, slot_val_ptr(fsp));
                        if(i._arg0 != 255) {
                            LLVMBuildStore(b, fbits, lres_alloca);
                        }
                        LLVMBuildBr(b, ca_done);

                        LLVMPositionBuilderAtEnd(b, in_bb);
                        LLVMValueRef ires = (opch == '+') ? LLVMBuildAdd(b, fv, rv_i64, "cia")
                                          : (opch == '-') ? LLVMBuildSub(b, fv, rv_i64, "cis")
                                                          : LLVMBuildMul(b, fv, rv_i64, "cim");
                        LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_INTEGER, false), slot_type_ptr(fsp));
                        LLVMBuildStore(b, ires, slot_val_ptr(fsp));
                        if(i._arg0 != 255) {
                            LLVMBuildStore(b, ires, lres_alloca);
                        }
                        LLVMBuildBr(b, ca_done);

                        LLVMPositionBuilderAtEnd(b, ca_done);
                        if(i._arg0 != 255) {
                            clear_vinst(F, i._arg0);
                            mark_dirty(F, i._arg0);
                            auto res_t = LLVMBuildSelect(b, any_f, LLVMConstInt(tag_ty, OT_FLOAT, false), LLVMConstInt(tag_ty, OT_INTEGER, false), "cat");
                            auto res_v = LLVMBuildLoad2(b, word, lres_alloca, "cav");
                            auto dsp = slot_ptr(F, i._arg0);
                            null_slot_fast(dsp);
                            LLVMBuildStore(b, res_t, slot_type_ptr(dsp));
                            LLVMBuildStore(b, res_v, slot_val_ptr(dsp));
                        }
                    };
                    if(self_reg < (SQInteger)F.known_inst_cls.size() && F.known_inst_cls[self_reg]) {
                        SQClass *kcls = F.known_inst_cls[self_reg];
                        LLVMValueRef kinst = F.known_inst_ptr[self_reg];
                        for(const auto &ps : F.plan.member_shapes[ip]) {
                            if(ps.cls == kcls) {
                                emit_field_comparith(kinst, ps.field_idx);
                                goto comparith_done;
                            }
                        }
                    }
                    {
                    if(self_reg < (SQInteger)F.vinst.size() && F.vinst[self_reg]) {
                        materialize_vinst(F, F.vinst[self_reg]);
                    }
                    auto rsp = slot_ptr(F, self_reg);
                    guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(rsp), "crt"),
                                                 LLVMConstInt(tag_ty, OT_INSTANCE, false), "cis_inst"), ip);
                    auto inst_p = LLVMBuildLoad2(b, pointer, slot_val_ptr(rsp), "cinst");
                    auto cls_p = LLVMBuildLoad2(b, pointer, byte_gep(inst_p, (SQInteger)offsetof(SQInstance, _class), "ccp"), "ccls");
                    auto done_bb = LLVMAppendBasicBlockInContext(c, fn, "cad");
                    for(size_t k = 0; k < F.plan.member_shapes[ip].size(); ++k) {
                        const auto &ps = F.plan.member_shapes[ip][k];
                        auto hit_bb = LLVMAppendBasicBlockInContext(c, fn, "cah");
                        auto miss_bb = (k + 1 < F.plan.member_shapes[ip].size()) ? LLVMAppendBasicBlockInContext(c, fn, "cam") : get_deopt_site(F, ip);
                        LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, cls_p, ptr_const((uintptr_t)ps.cls), "ccm"), hit_bb, miss_bb);
                        LLVMPositionBuilderAtEnd(b, hit_bb);
                        emit_field_comparith(inst_p, ps.field_idx);
                        LLVMBuildBr(b, done_bb);
                        if(k + 1 < F.plan.member_shapes[ip].size()) LLVMPositionBuilderAtEnd(b, miss_bb);
                    }
                    LLVMPositionBuilderAtEnd(b, done_bb);
                    if(F.plan.member_shapes[ip].size() == 1 && i._arg0 != self_reg) {
                        set_known_inst(F, self_reg, F.plan.member_shapes[ip][0].cls, inst_p);
                    }
                    }
                    }
                    comparith_done:
                    break;
                }
                materialize_slot(F, self_reg, F.plan.in_ft[ip][self_reg]);
                if(key_reg != self_reg) materialize_slot(F, key_reg, F.plan.in_ft[ip][key_reg]);
                if(rhs_reg != self_reg && rhs_reg != key_reg) materialize_slot(F, rhs_reg, F.plan.in_ft[ip][rhs_reg]);
                auto ok = helper_call((uintptr_t)&gen_comparith, word,
                                      {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(i._arg3),
                                       integer(i._arg0), integer(self_reg), integer(key_reg), integer(rhs_reg)});
                reload_svals();
                check_err(ok);
                epoch_dirty = true;
                if(i._arg0 != 255) mark_dirty(F, i._arg0);
                break;
            }
            case _OP_THROW:
                materialize_slot(F, i._arg0, F.plan.in_ft[ip][i._arg0]);
                helper_call((uintptr_t)&gen_throw_err, word, {vm_p, frame_sbase_i64(F), integer(i._arg0)});
                LLVMBuildBr(b, err_bb);
                terminal = true;
                break;
            case _OP_RETURN: {
                if(F.parent == nullptr) {
                    if(i._arg0 == 255) {
                        store_scalar_slot_fast(out_p, OT_NULL, integer(0));
                    } else if(is_unboxed(F.plan.in_ft[ip][i._arg1])) {
                        store_scalar_slot_fast(out_p, sq_type_of_ft(F.plan.in_ft[ip][i._arg1]), load_u(i._arg1));
                    } else {
                        copy_slot_fast(out_p, slot_ptr(F, i._arg1));
                    }
                    cleanup_dirty_boxed(F);
                    LLVMBuildRet(b, integer(SQ_JIT_NATIVE_RETURNED));
                } else {
                    if(F.ret_uval) {
                        if(i._arg0 != 255 && is_unboxed(F.plan.in_ft[ip][i._arg1])) {
                            LLVMBuildStore(b, load_u(i._arg1), F.ret_uval);
                        } else {
                            // Shouldn't happen when ret_ft matched; safe fallback:
                            LLVMBuildStore(b, integer(0), F.ret_uval);
                        }
                    } else if(F.ret_vinst) {
                        if(i._arg0 != 255 && i._arg1 < (SQInteger)F.vinst.size() && F.vinst[i._arg1]) {
                            VInst *svi = F.vinst[i._arg1];
                            if(svi != F.ret_vinst && svi->cls == F.ret_vinst->cls) {
                                for(size_t f = 0; f < F.ret_vinst->field_tag.size(); ++f) {
                                    LLVMBuildStore(b, LLVMBuildLoad2(b, tag_ty, svi->field_tag[f], "rvft"), F.ret_vinst->field_tag[f]);
                                    LLVMBuildStore(b, LLVMBuildLoad2(b, word, svi->field_val[f], "rvfv"), F.ret_vinst->field_val[f]);
                                }
                            }
                        }
                    } else if(F.ret_box_dst) {
                        if(i._arg0 == 255) {
                            store_scalar_slot_fast(F.ret_box_dst, OT_NULL, integer(0));
                        } else if(is_unboxed(F.plan.in_ft[ip][i._arg1])) {
                            store_scalar_slot_fast(F.ret_box_dst, sq_type_of_ft(F.plan.in_ft[ip][i._arg1]), load_u(i._arg1));
                        } else {
                            copy_slot_fast(F.ret_box_dst, slot_ptr(F, i._arg1));
                        }
                    }
                    cleanup_dirty_boxed(F);
                    LLVMBuildBr(b, F.ret_bb);
                }
                terminal = true;
                break;
            }
            default:
                return false;
            }
            if(!terminal) {
                if(ip + 1 < N) emit_edge_br(F, F.plan.out_ft[ip], ip + 1, blocks);
                else {
                    cleanup_dirty_boxed(F);
                    if(F.parent == nullptr) LLVMBuildRet(b, integer(SQ_JIT_NATIVE_RETURNED));
                    else LLVMBuildBr(b, F.ret_bb);
                }
            }
        }

        // Populate lazily-created cold deoptimization blocks for this frame!
        for(SQInteger ip = 0; ip < N; ++ip) {
            if(!F.deopt_bbs[ip]) continue;
            LLVMPositionBuilderAtEnd(b, F.deopt_bbs[ip]);
            // If this is an _OP_SET whose key _OP_LOAD was skipped, restore stack[key_reg] = const_key first!
            if(F.plan.set_key_load_ip[ip] >= 0) {
                const auto &si = p->_instructions[ip];
                const auto &li = p->_instructions[F.plan.set_key_load_ip[ip]];
                copy_slot_fast(raw_slot_ptr(F.slot_offset + si._arg2), ptr_const((uintptr_t)&p->_literals[li._arg1]));
            }
            emit_deopt_sequence(F, ip, false, -1);
        }
        return true;
    }
};

static bool compile_general_impl(SQFunctionProto *p, SQObjectPtr *entry_stack, SQClosure *closure, SQJitNative *native) {
    if(!proto_opcodes_supported(p, true) || !native) return false;

    SQSharedState *ss = p->_sharedstate;
    SQUnsignedInteger compiled_epoch = ss->_jit_class_epoch;

    std::vector<SQClass *> tracked_classes;
    std::vector<SQFunctionProto *> tracked_protos;
    GenEmitter::FrameState root;
    if(!build_proto_plan(p, entry_stack, closure, nullptr, tracked_classes, tracked_protos, root.plan))
        return false;

    std::unique_ptr<GenArtifact> artifact(new GenArtifact);

    LLVMErrorRef jit_err = LLVMErrorSuccess;
    artifact->shared_jit = sqgi_llvm::get_or_create_shared_jit(sqjit_context(ss), &jit_err);
    checked(jit_err);
    LLVMOrcLLJITRef jit = artifact->shared_jit->jit;

    sqgi_llvm::ModuleBuilder ir("squirrel_general");
    LLVMContextRef c = ir.c;
    LLVMBuilderRef b = ir.b;
    auto word = LLVMInt64TypeInContext(c);
    auto i32 = LLVMInt32TypeInContext(c);
    auto i8 = LLVMInt8TypeInContext(c);
    auto real = LLVMDoubleTypeInContext(c);
    auto pointer = LLVMPointerTypeInContext(c, 0);
    auto void_ty = LLVMVoidTypeInContext(c);
    auto tag_ty = LLVMIntTypeInContext(c, (unsigned)(sizeof(SQObjectType) * 8));

    std::string direct_name = artifact->shared_jit->unique_symbol("sqjit_gen_dir");
    std::string wrap_name = direct_name + "_wrap";

    LLVMTypeRef dir_params[] = {pointer, pointer, word, pointer};
    auto dir_fn_ty = LLVMFunctionType(word, dir_params, 4, false);
    auto fn = LLVMAddFunction(ir.module, direct_name.c_str(), dir_fn_ty);

    auto entry_bb = LLVMAppendBasicBlockInContext(c, fn, "entry");
    auto guard_bb = LLVMAppendBasicBlockInContext(c, fn, "guards");
    auto body_start_bb = LLVMAppendBasicBlockInContext(c, fn, "body_start");
    auto err_bb = LLVMAppendBasicBlockInContext(c, fn, "err");
    auto entry_guard_fail_bb = LLVMAppendBasicBlockInContext(c, fn, "entry_guard_fail");

    LLVMPositionBuilderAtEnd(b, err_bb);
    LLVMBuildRet(b, LLVMConstInt(word, (unsigned long long)SQ_JIT_NATIVE_ERROR, true));
    LLVMPositionBuilderAtEnd(b, entry_guard_fail_bb);
    LLVMBuildRet(b, LLVMConstInt(word, (unsigned long long)SQ_JIT_NATIVE_GUARD_FAILED, true));

    // All allocas go into entry_bb via ir.alloca_b!
    LLVMPositionBuilderAtEnd(ir.alloca_b, entry_bb);
    auto svals_alloca = LLVMBuildAlloca(ir.alloca_b, pointer, "svals");
    auto tmp_bool = LLVMBuildAlloca(ir.alloca_b, word, "tmp_bool");
    auto lres_alloca = LLVMBuildAlloca(ir.alloca_b, word, "lres");
    auto call_res_alloca = LLVMBuildAlloca(ir.alloca_b, LLVMArrayType2(i8, sizeof(SQObjectPtr)), "cres");
    LLVMSetAlignment(call_res_alloca, alignof(SQObjectPtr));

    GenEmitter em{ir, c, b, ir.alloca_b, word, i32, i8, real, pointer, void_ty, tag_ty,
                  fn, LLVMGetParam(fn, 0), LLVMGetParam(fn, 1), LLVMGetParam(fn, 2), LLVMGetParam(fn, 3),
                  svals_alloca, tmp_bool, lres_alloca, call_res_alloca,
                  err_bb, entry_guard_fail_bb,
                  ss, compiled_epoch, artifact.get(), tracked_classes, tracked_protos,
                  false, false, p->_stacksize, 0, {}, false};

    root.clo_v = LLVMGetParam(fn, 1);
    root.slot_offset = 0;
    root.parent = nullptr;
    root.alias_parent_slot.assign(p->_stacksize, -1);

    // Pre-allocate root's unboxed allocas so entry guards can unbox parameters directly into them!
    root.uval.assign(p->_stacksize, nullptr);
    for(SQInteger r = 0; r < p->_stacksize; ++r) {
        if(root.plan.ever_unboxed[r]) {
            root.uval[r] = em.make_alloca(word, ("ru_" + std::to_string(r)).c_str());
        }
    }

    // Emit body starting at body_start_bb (so we know final global_needs_epoch, global_uses_float, max_needed_slots, tracked_classes/protos!)
    LLVMPositionBuilderAtEnd(b, body_start_bb);
    em.active_protos.push_back(p);
    if(!em.emit_frame_body_inner(root, 0)) return false;
    em.active_protos.pop_back();

    // Any tracked class or proto is guarded by ss->_jit_class_epoch
    // (which increments on class mutation, delegate mutation, ~SQClass, and ~SQFunctionProto)!
    if(!tracked_classes.empty() || !tracked_protos.empty()) {
        em.global_needs_epoch = true;
    }

    // Finish entry_bb -> guard_bb -> body_start_bb!
    LLVMBuildBr(ir.alloca_b, guard_bb);
    LLVMPositionBuilderAtEnd(b, guard_bb);

    auto guard_entry = [&](LLVMValueRef cond) {
        auto next = LLVMAppendBasicBlockInContext(c, fn, "eok");
        LLVMBuildCondBr(b, cond, next, entry_guard_fail_bb);
        LLVMPositionBuilderAtEnd(b, next);
    };

    if(em.global_needs_epoch) {
        auto cur_ep = LLVMBuildLoad2(b, word, em.ptr_const((uintptr_t)&ss->_jit_class_epoch), "ep");
        guard_entry(LLVMBuildICmp(b, LLVMIntEQ, cur_ep, em.integer((SQInteger)compiled_epoch), "epok"));
    }
    // If inlined callees need extra VM stack slots above p->_stacksize, check stack slack once at entry!
    if(em.max_needed_slots > p->_stacksize) {
        auto stk_sz = LLVMBuildLoad2(b, word, em.byte_gep(em.vm_p, (SQInteger)offsetof(SQVM, _stack) + SQObjectPtrVec::RawSizeOffset(), "sszp"), "ssz");
        auto need = LLVMBuildAdd(b, em.sbase_v, em.integer(em.max_needed_slots + MIN_STACK_OVERHEAD), "need");
        guard_entry(LLVMBuildICmp(b, LLVMIntSLE, need, stk_sz, "stk_ok"));
    }
    em.reload_svals();

    // Unbox scalar parameters into root.uval[a]; zero-init other root.uval[r]
    for(SQInteger r = 0; r < p->_stacksize; ++r) {
        if(!root.uval[r]) continue;
        if(r >= 1 && r < p->_nparameters && is_unboxed(root.plan.in_ft[0][r])) {
            auto sp = em.raw_slot_ptr(r);
            auto t = LLVMBuildLoad2(b, tag_ty, em.slot_type_ptr(sp), "pt");
            guard_entry(LLVMBuildICmp(b, LLVMIntEQ, t, LLVMConstInt(tag_ty, sq_type_of_ft(root.plan.in_ft[0][r]), false), "ptok"));
            LLVMBuildStore(b, LLVMBuildLoad2(b, word, em.slot_val_ptr(sp), "pv"), root.uval[r]);
        } else {
            LLVMBuildStore(b, em.integer(0), root.uval[r]);
        }
    }
    LLVMBuildBr(b, body_start_bb);

    // Emit standard SQJitNativeObjectFn wrapper: (SQObjectPtr *stack, SQObjectPtr *result, SQClosure *closure)
    // Check FP environment ONCE on entry from C++/VM so JIT-to-JIT direct calls skip serializing fpcr reads!
    LLVMTypeRef wrap_params[] = {pointer, pointer, pointer};
    auto wrap_fn = LLVMAddFunction(ir.module, wrap_name.c_str(), LLVMFunctionType(word, wrap_params, 3, false));
    auto wb = LLVMAppendBasicBlockInContext(c, wrap_fn, "entry");
    LLVMPositionBuilderAtEnd(b, wb);
    if(em.global_uses_float) {
        auto fp_ok = em.helper_call((uintptr_t)&gen_fp_env_safe, word, {});
        auto ok_bb = LLVMAppendBasicBlockInContext(c, wrap_fn, "fp_ok");
        auto fail_bb = LLVMAppendBasicBlockInContext(c, wrap_fn, "fp_fail");
        LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntNE, fp_ok, em.integer(0), "fpok"), ok_bb, fail_bb);
        LLVMPositionBuilderAtEnd(b, fail_bb);
        LLVMBuildRet(b, em.integer(SQ_JIT_NATIVE_GUARD_FAILED));
        LLVMPositionBuilderAtEnd(b, ok_bb);
    }
    auto ctx_p = em.ptr_const((uintptr_t)&sqjit_context(ss));
    auto vm_val = LLVMBuildLoad2(b, pointer, em.byte_gep(ctx_p, (SQInteger)offsetof(SQJitContext, active_vm), "vmp"), "vm");
    auto sb_val = LLVMBuildLoad2(b, word, em.byte_gep(vm_val, (SQInteger)offsetof(SQVM, _stackbase), "sbp"), "sb");
    LLVMValueRef wargs[] = {vm_val, LLVMGetParam(wrap_fn, 2), sb_val, LLVMGetParam(wrap_fn, 1)};
    LLVMBuildRet(b, LLVMBuildCall2(b, dir_fn_ty, fn, wargs, 4, "res"));

    char *err = nullptr;
    if(LLVMVerifyModule(ir.module, LLVMReturnStatusAction, &err)) {
        if(sqjit_diag_trace_enabled(p)) {
            std::fprintf(stderr, "[sqjit-gen] LLVMVerifyModule failed for '%s': %s\n",
                         sq_type(p->_name) == OT_STRING ? _stringval(p->_name) : "<anon>",
                         err ? err : "(null)");
        }
        if(err) LLVMDisposeMessage(err);
        return false;
    }
    if(err) LLVMDisposeMessage(err);

    if(em.global_uses_float) checked(sqjit_llvm_fold_float_chains(ir.module));
    checked(artifact->shared_jit->run_o1_passes(ir.module));
    auto tsm = ir.take_module();

    LLVMOrcExecutorAddress wrap_addr = 0, dir_addr = 0;
    {
        std::lock_guard<std::mutex> lock(artifact->shared_jit->mutex);
        artifact->rt = LLVMOrcJITDylibCreateResourceTracker(LLVMOrcLLJITGetMainJITDylib(jit));
        checked(sqgi_llvm::add_module_with_rt(jit, artifact->rt, tsm, artifact->shared_jit->get_target_machine_locked()));
        checked(LLVMOrcLLJITLookup(jit, &wrap_addr, wrap_name.c_str()));
        checked(LLVMOrcLLJITLookup(jit, &dir_addr, direct_name.c_str()));
    }

    native->_code.SetExternal((void *)(uintptr_t)wrap_addr, artifact.release(), GenArtifact::release);
    native->_direct_entry = (void *)(uintptr_t)dir_addr;
    native->_general_tier = SQ_JIT_GENERAL_DIRECT;
    native->_requires_vm_frame = true;
    native->_stack_live_slots = p->_stacksize;
    native->_stack_storage_slots = p->_stacksize;
    return true;
}

} // namespace

SQJitCompileResult sqjit_llvm_general_compile(SQFunctionProto *p, SQObjectPtr *stack,
                                              SQClosure *closure, SQJitNative *native) {
    const char *ir_env = std::getenv("SQGI_JIT_IR");
    if(!ir_env || ir_env[0] != '0') {
        SQJitCompileResult ir_res = sqjit_ir_compile(p, stack, closure, native);
        if(ir_res.compiled) return ir_res;
    }
    try {
        if(compile_general_impl(p, stack, closure, native))
            return SQJitCompileResult::Success(SQ_JIT_BACKEND_LLVM);
    } catch(const std::exception &) {
    }
    return SQJitCompileResult();
}
