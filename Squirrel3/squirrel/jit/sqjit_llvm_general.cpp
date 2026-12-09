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
#include "sqjit_llvm_general.h"
#include "llvm_jit.h"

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

extern bool sq_nativeclosure_is_default_len(SQNativeClosure *);
extern bool sq_nativeclosure_is_array_append(SQNativeClosure *);
extern bool sq_nativeclosure_is_default_tostring(SQNativeClosure *);

namespace {

static void checked(LLVMErrorRef e) {
    if(e) {
        char *msg = LLVMGetErrorMessage(e);
        std::string s = msg ? msg : "LLVM general JIT error";
        if(msg) LLVMDisposeMessage(msg);
        throw std::runtime_error(s);
    }
}

static void ensure_llvm_target() {
    static std::once_flag once;
    std::call_once(once, []() {
        LLVMInitializeNativeTarget();
        LLVMInitializeNativeAsmPrinter();
    });
}

struct GenArtifact {
    std::shared_ptr<sqgi_llvm::SharedJit> shared_jit;
    LLVMOrcResourceTrackerRef rt = nullptr;
    std::vector<SQObjectPtr> weak_classes;
    std::vector<SQClass *> raw_classes;
    std::vector<SQObjectPtr> weak_protos;
    std::vector<SQFunctionProto *> raw_protos;
    ~GenArtifact() {
        if(shared_jit && rt) shared_jit->remove_rt(rt);
    }
    static void release(void *p) { delete static_cast<GenArtifact *>(p); }
};

struct GenIR {
    LLVMOrcThreadSafeContextRef thread = LLVMOrcCreateNewThreadSafeContext();
    LLVMContextRef c = LLVMOrcThreadSafeContextGetContext(thread);
    LLVMModuleRef module = LLVMModuleCreateWithNameInContext("squirrel_general", c);
    LLVMBuilderRef b = LLVMCreateBuilderInContext(c);
    LLVMBuilderRef alloca_b = LLVMCreateBuilderInContext(c);
    ~GenIR() {
        LLVMDisposeBuilder(alloca_b);
        LLVMDisposeBuilder(b);
        if(module) LLVMDisposeModule(module);
        LLVMOrcDisposeThreadSafeContext(thread);
    }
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
    if(sq_type(recv) == OT_TABLE) {
        SQObjectPtr *slot = _table(recv)->GetRawSlot(key);
        if(slot) {
            *slot = val;
            if(_table(recv)->_jit_epoch_guard) _ss(vm)->_jit_class_epoch++;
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
    if(sq_type(stack[recv_reg]) == OT_TABLE && sq_type(stack[key_reg]) != OT_NULL) {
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
    if(sq_type(stack[recv_reg]) == OT_TABLE) {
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

static SQInteger gen_arith_slow(SQVM *vm, SQClosure *cur_clo, SQInteger stackbase, SQInteger ip,
                                SQInteger op, SQInteger dst, SQInteger lhs_reg, SQInteger rhs_reg) {
    sync_ci_ip(vm, cur_clo, ip);
    SQObjectPtr *stack = &vm->_stack._vals[stackbase];
    if(op == '+' && (sq_type(stack[lhs_reg]) == OT_STRING || sq_type(stack[rhs_reg]) == OT_STRING)) {
        return gen_str_concat(vm, &stack[dst], &stack[lhs_reg], &stack[rhs_reg]);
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
    SQObjectPtr res;
    if(!vm->NEG_OP(res, stack[src_reg])) return 0;
    stack = &vm->_stack._vals[stackbase];
    stack[dst] = res;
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
// Note: inline fast push wrote raw OT_CLOSURE + clo to ci->_closure WITHOUT AddRef,
// so we AddRef clo first to transfer real ownership to ci->_closure before LeaveFrame/ET_RESUME_VM.
static SQInteger gen_direct_call_epilogue(SQVM *vm, SQClosure *clo, SQInteger newbase, SQInteger nargs,
                                          SQInteger st, SQObjectPtr *out) {
    clo->_uiRef++;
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
        if(fp->_jit) fp->_jit->_side_exit_count++;
        SQInteger old_traps = vm->_suspended_traps;
        SQBool old_root = vm->_suspended_root;
        vm->_suspended_traps = 0;
        vm->_suspended_root = SQTrue;
        // Mark the callee frame (which may have inlined child frames above it if -2) as root!
        // Find the callee frame at depth matching newbase, or current ci if not -2.
        if(resume_ip == -2) {
            // Walk down to the frame we pushed for clo: its ci->_root should be SQTrue when returning.
            for(SQInteger c = vm->_callsstacksize - 1; c >= 0; --c) {
                if(vm->_callsstack[c]._target == -1 && c > 0) {
                    vm->_callsstack[c]._root = SQTrue;
                    break;
                }
            }
            vm->_suspended_root = vm->ci->_root;
        }
        SQObjectPtr dummy;
        bool ok = vm->Execute(dummy, 0, 0, *out, SQFalse, SQVM::ET_RESUME_VM);
        vm->_suspended_traps = old_traps;
        vm->_suspended_root = old_root;
        return ok ? 1 : 0;
    }
    // SQ_JIT_NATIVE_GUARD_FAILED
    vm->LeaveFrame();
    SQObjectPtr clo_obj(clo);
    return vm->Call(clo_obj, nargs, newbase, *out, SQFalse) ? 1 : 0;
}

static SQInteger gen_call_closure_direct(SQVM *vm, SQClosure *clo, SQInteger newbase, SQInteger nargs, SQObjectPtr *out) {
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
    if(jit && jit->_entry && !vm->_debughook && !clo->_env && !fp->_varparams &&
       fp->_nparameters == nargs && jit->_entry->_direct_entry) {
        SQJitNative *nat = jit->_entry;
        SQInteger newtop = newbase + fp->_stacksize;
        if(!vm->EnterFrame(newbase, newtop, false)) return 0;
        vm->ci->_closure = clo;
        vm->ci->_literals = fp->_literals;
        vm->ci->_ip = fp->_instructions;
        vm->ci->_target = -1;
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
            jit->_side_exit_count++;
            SQInteger old_traps = vm->_suspended_traps;
            SQBool old_root = vm->_suspended_root;
            vm->_suspended_traps = 0;
            vm->_suspended_root = SQTrue;
            if(resume_ip == -2) {
                for(SQInteger c = vm->_callsstacksize - 1; c >= 0; --c) {
                    if(vm->_callsstack[c]._target == -1 && c > 0) {
                        vm->_callsstack[c]._root = SQTrue;
                        break;
                    }
                }
                vm->_suspended_root = vm->ci->_root;
            }
            SQObjectPtr dummy;
            bool ok = vm->Execute(dummy, 0, 0, *out, SQFalse, SQVM::ET_RESUME_VM);
            vm->_suspended_traps = old_traps;
            vm->_suspended_root = old_root;
            return ok ? 1 : 0;
        }
        vm->LeaveFrame();
    }
    if(jit && jit->_entry && !jit->_entry->_requires_vm_frame && !vm->_debughook &&
       sqjit_try_execute_closure(vm, clo, &vm->_stack._vals[newbase], nargs, *out)) {
        return 1;
    }
    SQObjectPtr clo_obj(clo);
    return vm->Call(clo_obj, nargs, newbase, *out, SQFalse) ? 1 : 0;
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
        SQInteger cr = gen_call_closure_direct(vm, _closure(clo), newbase, nargs, &res);
        if(cr == 0) return 0;
        if(cr == 2) { if(extra_out) *extra_out = res; return 2; }
        if(dst != 255) vm->_stack._vals[stackbase + dst] = res;
        return 1;
    }
    case OT_NATIVECLOSURE: {
        SQNativeClosure *nc = _nativeclosure(clo);
        if(nargs == 1 && sq_nativeclosure_is_default_len(nc)) {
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
        }
        bool suspend = false, tailcall = false;
        SQInteger target = (dst == 255) ? -1 : dst;
        if(!vm->CallNative(nc, nargs, newbase, res, (SQInt32)target, suspend, tailcall)) return 0;
        if(suspend) {
            vm->_suspended = SQTrue;
            vm->_suspended_target = target;
            vm->_suspended_root = vm->ci->_root;
            vm->_suspended_traps = vm->ci->_etraps;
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
                CS_METHOD_DIRECT, CS_CLOSURE_PROTO_DIRECT };
    Kind kind;
    SQInteger prep_ip;
    SQInteger recv_reg;
    std::vector<std::pair<SQClass *, SQClosure *>> targets; // for CS_METHOD_DIRECT
    SQFunctionProto *target_proto;                          // for CS_CLOSURE_PROTO_DIRECT
    SQClosure *sample_closure;                              // for outer-type hints
    bool needs_epoch;
    CallSiteSpec(Kind k = CS_GENERAL, SQInteger p_ip = -1, SQInteger r_reg = -1,
                 std::vector<std::pair<SQClass *, SQClosure *>> t = {},
                 SQFunctionProto *tp = nullptr, SQClosure *sc = nullptr, bool ne = false)
        : kind(k), prep_ip(p_ip), recv_reg(r_reg), targets(std::move(t)),
          target_proto(tp), sample_closure(sc), needs_epoch(ne) {}
};

static bool proto_opcodes_supported(SQFunctionProto *p, bool allow_closure_op) {
    if(!p || p->_bgenerator || p->_ninstructions <= 0 || p->_ninstructions > 1024 ||
       p->_stacksize <= 0 || p->_stacksize > 255) return false;
    const SQInteger N = p->_ninstructions;
    for(SQInteger ip = 0; ip < N; ++ip) {
        const auto &ins = p->_instructions[ip];
        auto op = ins.op;
        if(op == _OP_YIELD || op == _OP_RESUME || op == _OP_PUSHTRAP || op == _OP_POPTRAP ||
           op == _OP_COMPARITH || op == _OP_INC || op == _OP_PINC || op == _OP_NEWSLOTA ||
           op > _OP_CLOSE) {
            return false;
        }
        if(!allow_closure_op && (op == _OP_CLOSURE || op == _OP_CLOSE)) return false;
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
    ProtoPlan &plan)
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
        if(i.op != _OP_GETK && i.op != _OP_GET && i.op != _OP_SET) continue;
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
                    SQMetaMethod mm = (i.op == _OP_SET) ? MT_SET : MT_GET;
                    if(sq_type(cls->_metamethods[mm]) != OT_NULL) { ok = false; break; }
                    ps.push_back(PolyShape(cls, se.member_index, se.val_types, false));
                    register_class(cls);
                }
                if(ok && !ps.empty()) {
                    plan.member_shapes[ip] = std::move(ps);
                    plan.member_const_keys[ip] = const_key;
                }
            }
        }
        if(plan.member_shapes[ip].empty() && i.op == _OP_GETK && ip < (SQInteger)p->_membercache.size()) {
            const auto &mc = p->_membercache[ip];
            if(mc._kind == SQ_MEMBER_CACHE_INSTANCE_FIELD && sq_type(mc._owner) == OT_CLASS) {
                SQClass *cls = _class(mc._owner);
                if(cls->_locked && mc._index >= 0 && mc._index < (SQInteger)cls->_defaultvalues.size() &&
                   sq_type(cls->_metamethods[MT_GET]) == OT_NULL) {
                    uint16_t vt = sqjit_type_mask_of(sq_type(cls->_defaultvalues[mc._index].val));
                    plan.member_shapes[ip].push_back(PolyShape(cls, (int32_t)mc._index, vt, false));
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
        if(prep >= 0) {
            const auto &pi = p->_instructions[prep];
            if(pi.op == _OP_PREPCALLK && pi._arg0 == i._arg1 && pi._arg3 == i._arg2 && pi._arg0 != pi._arg3) {
                bool safe_between = true;
                for(SQInteger at = prep + 1; at < ip; ++at) {
                    if(plan.analysis.facts[at].reads.test(pi._arg0) || plan.analysis.facts[at].reads.test(pi._arg3) ||
                       plan.analysis.facts[at].writes.test(pi._arg0) || plan.analysis.facts[at].writes.test(pi._arg3)) {
                        safe_between = false; break;
                    }
                }
                bool dead_after = true;
                if(ip + 1 < N && i.op == _OP_CALL) {
                    if(plan.analysis.live_in[ip + 1].test(pi._arg0) && pi._arg0 != i._arg0) dead_after = false;
                    if(plan.analysis.live_in[ip + 1].test(pi._arg3) && pi._arg3 != i._arg0) dead_after = false;
                }
                if(safe_between && dead_after && i.op == _OP_CALL) {
                    if(i._arg3 == 1 && lit_is_str(pi._arg1, "len", 3)) {
                        SQObjectPtr slen_val;
                        bool arr_ok = sq_type(ss->_array_len_closure) == OT_NATIVECLOSURE &&
                                      sq_nativeclosure_is_default_len(_nativeclosure(ss->_array_len_closure));
                        bool str_ok = _table(ss->_string_default_delegate)->GetStr(_SC("len"), 3, slen_val) &&
                                      sq_type(slen_val) == OT_NATIVECLOSURE &&
                                      sq_nativeclosure_is_default_len(_nativeclosure(slen_val));
                        if(arr_ok && str_ok) {
                            plan.call_specs[ip] = CallSiteSpec(CallSiteSpec::CS_LEN, prep, pi._arg2, {}, nullptr, nullptr, true);
                            plan.skip_prep[prep] = true; plan.needs_epoch = true; matched = true;
                        }
                    } else if(i._arg3 == 2 && lit_is_str(pi._arg1, "append", 6) &&
                              sq_type(ss->_array_append_closure) == OT_NATIVECLOSURE &&
                              sq_nativeclosure_is_array_append(_nativeclosure(ss->_array_append_closure))) {
                        plan.call_specs[ip] = CallSiteSpec(CallSiteSpec::CS_APPEND, prep, pi._arg2, {}, nullptr, nullptr, true);
                        plan.skip_prep[prep] = true; plan.needs_epoch = true; matched = true;
                    } else if(i._arg3 == 1 && lit_is_str(pi._arg1, "tofloat", 7)) {
                        SQObjectPtr val;
                        if(_table(ss->_number_default_delegate)->GetStr(_SC("tofloat"), 7, val) && sq_type(val) == OT_NATIVECLOSURE) {
                            plan.call_specs[ip] = CallSiteSpec(CallSiteSpec::CS_TOFLOAT, prep, pi._arg2, {}, nullptr, nullptr, true);
                            plan.skip_prep[prep] = true; plan.needs_epoch = true; matched = true;
                        }
                    } else if(i._arg3 == 1 && lit_is_str(pi._arg1, "tointeger", 9)) {
                        SQObjectPtr val;
                        if(_table(ss->_number_default_delegate)->GetStr(_SC("tointeger"), 9, val) && sq_type(val) == OT_NATIVECLOSURE) {
                            plan.call_specs[ip] = CallSiteSpec(CallSiteSpec::CS_TOINT, prep, pi._arg2, {}, nullptr, nullptr, true);
                            plan.skip_prep[prep] = true; plan.needs_epoch = true; matched = true;
                        }
                    } else if(i._arg3 == 1 && lit_is_str(pi._arg1, "tostring", 8)) {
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
                            if(!cls->_locked || tc->_env || tc->_function->_bgenerator || tc->_function->_varparams ||
                               tc->_function->_ndefaultparams || tc->_function->_nparameters != i._arg3) { ok = false; break; }
                            targs.push_back({cls, tc});
                            register_class(cls);
                        }
                        if(ok && !targs.empty()) {
                            plan.call_specs[ip] = CallSiteSpec(CallSiteSpec::CS_METHOD_DIRECT, prep, pi._arg2, std::move(targs), nullptr, nullptr, true);
                            plan.skip_prep[prep] = true; plan.needs_epoch = true; matched = true;
                        }
                    }
                }
            }
        }
        // Check proto-monomorphic closure call (e.g. `local fn = this.handlers[ch]; return fn(payload)`!)
        if(!matched && fb && ip < (SQInteger)fb->sites.size()) {
            const auto &sf = fb->sites[ip];
            if(sf.call_count == 1 && sq_type(sf.calls[0].weak_target) == OT_WEAKREF &&
               sq_type(sf.calls[0].weak_class) == OT_NULL) {
                const SQObject &to = _weakref(sf.calls[0].weak_target)->_obj;
                if(sq_type(to) == OT_CLOSURE) {
                    SQClosure *tc = _closure(to);
                    SQFunctionProto *tfp = tc->_function;
                    if(!tc->_env && !tfp->_bgenerator && !tfp->_varparams && !tfp->_ndefaultparams &&
                       tfp->_nparameters == i._arg3) {
                        register_proto(tfp);
                        plan.call_specs[ip] = CallSiteSpec(CallSiteSpec::CS_CLOSURE_PROTO_DIRECT, -1, -1, {}, tfp, tc, false);
                        matched = true;
                    }
                }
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
                case _OP_NOT: case _OP_EQ: case _OP_NE: case _OP_EXISTS: case _OP_INSTANCEOF:
                    set_out(out, i._arg0, FT_BOOL);
                    break;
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
            } else if(i.op == _OP_JZ || i.op == _OP_JCMP) {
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
            }
            rft = ft_join(rft, rt);
        }
        if(plan.call_specs[ip].kind == CallSiteSpec::CS_TOFLOAT) plan.uses_float = true;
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

    plan.ret_ft = (rft == FT_UNDEF) ? FT_BOXED : rft;
    for(SQInteger l = 0; l < p->_nliterals; ++l)
        if(sq_type(p->_literals[l]) == OT_FLOAT) plan.uses_float = true;

    return true;
}

// ---------------- Recursive LLVM Emitter (Root + Speculative Inlining) ----------------

struct GenEmitter {
    GenIR &ir;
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
        std::vector<LLVMBasicBlockRef> deopt_bbs;
        // For inlined return:
        LLVMBasicBlockRef ret_bb = nullptr;
        LLVMValueRef ret_uval = nullptr;
        LLVMValueRef ret_box_dst = nullptr; // caller's SQObjectPtr* if ret_ft == FT_BOXED
    };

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

    LLVMValueRef raw_slot_ptr(SQInteger abs_slot_offset) {
        auto svals = LLVMBuildLoad2(b, pointer, svals_alloca, "sv");
        auto idx = LLVMBuildAdd(b, sbase_v, integer(abs_slot_offset), "si");
        auto off = LLVMBuildMul(b, idx, integer((SQInteger)sizeof(SQObjectPtr)), "so");
        return LLVMBuildGEP2(b, i8, svals, &off, 1, "sp");
    }

    LLVMValueRef slot_ptr(const FrameState &F, SQInteger r) {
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

    void guard_deopt(FrameState &F, LLVMValueRef cond, SQInteger ip) {
        auto next = LLVMAppendBasicBlockInContext(c, fn, "ok");
        LLVMBuildCondBr(b, cond, next, get_deopt(F, ip));
        LLVMPositionBuilderAtEnd(b, next);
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
        emit_deopt_sequence(F, next_ip, true, dst_reg);
        LLVMPositionBuilderAtEnd(b, ok_bb);
    }

    void emit_epoch_check(FrameState &F, SQInteger at_ip, bool require = false) {
        if(require) global_needs_epoch = true;
        if(!global_needs_epoch) return;
        auto ep_p = ptr_const((uintptr_t)&ss->_jit_class_epoch);
        auto cur_ep = LLVMBuildLoad2(b, word, ep_p, "ep");
        guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, cur_ep, integer((SQInteger)compiled_epoch), "epok"), at_ip);
    }

    // Reconcile unboxed -> boxed transitions on CFG edge (from_out -> succ_in) and branch to blocks[succ]!
    void emit_edge_br(FrameState &F, const std::vector<FlowType> &edge_out, SQInteger succ,
                      const std::vector<LLVMBasicBlockRef> &blocks) {
        const auto &succ_in = F.plan.in_ft[succ];
        const SQSlotSet &live = F.plan.analysis.live_in[succ];
        for(SQInteger r = 0; r < F.plan.p->_stacksize; ++r) {
            if(live.test(r) && is_unboxed(edge_out[r]) && succ_in[r] == FT_BOXED) {
                materialize_slot(F, r, edge_out[r]);
            }
        }
        LLVMBuildBr(b, blocks[succ]);
    }

    void emit_cond_edge_br(FrameState &F, LLVMValueRef cond, const std::vector<FlowType> &edge_out,
                           SQInteger true_succ, SQInteger false_succ,
                           const std::vector<LLVMBasicBlockRef> &blocks) {
        auto needs_recon = [&](SQInteger succ) -> bool {
            const auto &succ_in = F.plan.in_ft[succ];
            const SQSlotSet &live = F.plan.analysis.live_in[succ];
            for(SQInteger r = 0; r < F.plan.p->_stacksize; ++r)
                if(live.test(r) && is_unboxed(edge_out[r]) && succ_in[r] == FT_BOXED) return true;
            return false;
        };
        bool rt = needs_recon(true_succ), rf = needs_recon(false_succ);
        if(!rt && !rf) {
            LLVMBuildCondBr(b, cond, blocks[true_succ], blocks[false_succ]);
            return;
        }
        auto tbb = rt ? LLVMAppendBasicBlockInContext(c, fn, "er_t") : blocks[true_succ];
        auto fbb = rf ? LLVMAppendBasicBlockInContext(c, fn, "er_f") : blocks[false_succ];
        LLVMBuildCondBr(b, cond, tbb, fbb);
        if(rt) {
            LLVMPositionBuilderAtEnd(b, tbb);
            emit_edge_br(F, edge_out, true_succ, blocks);
        }
        if(rf) {
            LLVMPositionBuilderAtEnd(b, fbb);
            emit_edge_br(F, edge_out, false_succ, blocks);
        }
    }

    // Inline fast JIT-to-JIT direct call (bypasses SQVM::Execute and LeaveFrame on fast path!).
    // Assumes args are ALREADY in stack[newbase..newbase+nargs-1].
    // Writes result into call_res_alloca; checks error -> err_bb; reloads svals.
    void emit_fast_direct_call(FrameState &F, SQInteger ip, LLVMValueRef clo_ptr,
                               LLVMValueRef newbase, SQInteger nargs, bool known_valid_sig,
                               SQFunctionProto *known_fp = nullptr) {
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
        LLVMBuildStore(b, LLVMConstInt(i32, -1, true), byte_gep(nci, (SQInteger)offsetof(SQVM::CallInfo, _target), "tgp"));
        auto lits = known_fp ? ptr_const((uintptr_t)known_fp->_literals)
                             : LLVMBuildLoad2(b, pointer, byte_gep(fp_p, (SQInteger)offsetof(SQFunctionProto, _literals), "litsp"), "lits");
        auto insns = known_fp ? ptr_const((uintptr_t)known_fp->_instructions)
                              : LLVMBuildLoad2(b, pointer, byte_gep(fp_p, (SQInteger)offsetof(SQFunctionProto, _instructions), "insp"), "ins");
        LLVMBuildStore(b, lits, byte_gep(nci, (SQInteger)offsetof(SQVM::CallInfo, _literals), "clitp"));
        LLVMBuildStore(b, insns, byte_gep(nci, (SQInteger)offsetof(SQVM::CallInfo, _ip), "cipp"));
        // Store raw OT_CLOSURE + clo_ptr into nci->_closure WITHOUT refcount churn!
        auto nci_clo = byte_gep(nci, (SQInteger)offsetof(SQVM::CallInfo, _closure), "cclop");
        LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_CLOSURE, false), slot_type_ptr(nci_clo));
        LLVMBuildStore(b, LLVMBuildPtrToInt(b, clo_ptr, word, "cloi"), slot_val_ptr(nci_clo));

        LLVMBuildStore(b, LLVMBuildAdd(b, css, integer(1), "css1"), css_p);
        LLVMBuildStore(b, nci, ci_vp);
        LLVMBuildStore(b, newbase, sb_p);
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
        LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_NULL, false), slot_type_ptr(nci2_clo));
        LLVMBuildStore(b, integer(0), slot_val_ptr(nci2_clo));
        auto prev_css_off = LLVMBuildMul(b, LLVMBuildSub(b, css, integer(1), "pcss"), integer((SQInteger)sizeof(SQVM::CallInfo)), "pcio");
        auto prev_ci2 = LLVMBuildGEP2(b, i8, cstk2, &prev_css_off, 1, "pci2");
        LLVMBuildStore(b, css, css_p);
        LLVMBuildStore(b, prev_ci2, ci_vp);
        LLVMBuildStore(b, prev_sb, sb_p);
        LLVMBuildStore(b, prev_top, top_p);
        reload_svals();
        LLVMBuildBr(b, done_bb);

        LLVMPositionBuilderAtEnd(b, epil_bb);
        auto eok = helper_call((uintptr_t)&gen_direct_call_epilogue, word, {vm_p, clo_ptr, newbase, integer(nargs), st, call_res_alloca});
        reload_svals();
        check_err(eok);
        LLVMBuildBr(b, done_bb);

        // SLOW FALLBACK CALL PATH (uncompiled callee, stack grow, debug hook, etc.)
        LLVMPositionBuilderAtEnd(b, slow_bb);
        auto sok = helper_call((uintptr_t)&gen_call_closure_direct, word, {vm_p, clo_ptr, newbase, integer(nargs), call_res_alloca});
        reload_svals();
        check_err(sok);
        LLVMBuildBr(b, done_bb);

        LLVMPositionBuilderAtEnd(b, done_bb);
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
                bool is_k = (i.op == _OP_GETK);
                bool fb_arr = (fb && ip < (SQInteger)fb->sites.size() &&
                               fb->sites[ip].lhs_types == SQ_FB_ARRAY && fb->sites[ip].rhs_types == SQ_FB_INT);
                if(fb_arr && ((is_k && sq_type(fp->_literals[i._arg1]) == OT_INTEGER) ||
                              (!is_k && pl.in_ft[ip][i._arg2] == FT_INT))) break;
                return true;
            }
            case _OP_SET:
                if(pl.member_shapes[ip].empty()) return true;
                break;
            case _OP_CALL: case _OP_TAILCALL: {
                auto k = pl.call_specs[ip].kind;
                if(k == CallSiteSpec::CS_LEN || k == CallSiteSpec::CS_TOFLOAT || k == CallSiteSpec::CS_TOINT ||
                   k == CallSiteSpec::CS_TOSTR || k == CallSiteSpec::CS_METHOD_DIRECT ||
                   k == CallSiteSpec::CS_CLOSURE_PROTO_DIRECT) break;
                return true;
            }
            default:
                return true;
            }
        }
        return false;
    }

    // Check if a target callee closure is eligible for cross-function speculative inlining!
    bool can_inline_callee(SQFunctionProto *cfp, SQInteger depth) {
        if(depth >= 5 || !cfp) return false;
        if(cfp->_bgenerator || cfp->_varparams || cfp->_ndefaultparams) return false;
        if(cfp->_ninstructions <= 0 || cfp->_ninstructions > 160 || cfp->_stacksize > 48) return false;
        if(total_inlined_insns + cfp->_ninstructions > 600) return false;
        if(!proto_opcodes_supported(cfp, false)) return false;
        for(auto *ap : active_protos) if(ap == cfp) return false;
        return true;
    }

    // Verify recursively that an inline candidate has NO non-inlined calls (so vm->ci callstack stays exact!).
    bool proto_can_inline_fully(SQFunctionProto *cfp, SQInteger depth, SQInteger &budget) {
        if(!can_inline_callee(cfp, depth)) return false;
        if(budget + cfp->_ninstructions > 600) return false;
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
            if(!fb || ip >= (SQInteger)fb->sites.size()) { ok = false; break; }
            const auto &sf = fb->sites[ip];
            if(sf.call_count == 0 || sf.call_count > SQ_JIT_FB_MAX_POLY) { ok = false; break; }
            for(uint8_t k = 0; k < sf.call_count; ++k) {
                const auto &ce = sf.calls[k];
                if(sq_type(ce.weak_target) != OT_WEAKREF) { ok = false; break; }
                const SQObject &to = _weakref(ce.weak_target)->_obj;
                if(sq_type(to) != OT_CLOSURE) { ok = false; break; }
                SQClosure *tc = _closure(to);
                if(tc->_env || tc->_function->_nparameters != i._arg3) { ok = false; break; }
                if(!proto_can_inline_fully(tc->_function, depth + 1, budget)) { ok = false; break; }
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
        F.deopt_bbs.assign(N, nullptr);

        std::vector<LLVMBasicBlockRef> blocks(N);
        for(SQInteger ip = 0; ip < N; ++ip) {
            blocks[ip] = LLVMAppendBasicBlockInContext(c, fn, ("b" + std::to_string(depth) + "_" + std::to_string(ip)).c_str());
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
            if(F.plan.in_ft[ip][r] == FT_BOXED && F.plan.boxed_written[r]) {
                null_slot_fast(slot_ptr(F, r));
            }
            LLVMBuildStore(b, v, F.uval[r]);
        };

        auto emit_store_scalar = [&](SQInteger ip, SQInteger r, SQObjectType ot, LLVMValueRef v) {
            if(r == 255) return;
            if(is_unboxed(F.plan.out_ft[ip][r])) {
                store_u_at(ip, r, v);
            } else {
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
                LLVMRealPredicate pred = cmp_op == CMP_L ? LLVMRealOLT : cmp_op == CMP_LE ? LLVMRealOLE :
                                         cmp_op == CMP_G ? LLVMRealOGT : LLVMRealOGE;
                return LLVMBuildFCmp(b, pred, fl, fr, "fcmp");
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
                                   SQInteger recv_reg_override, SQInteger deopt_ip, bool &is_tail_terminated) -> bool {
            SQInteger budget = total_inlined_insns;
            if(!proto_can_inline_fully(cfp, depth + 1, budget)) return false;

            std::vector<FlowType> arg_fts(i._arg3, FT_BOXED);
            for(SQInteger a = 1; a < i._arg3; ++a) arg_fts[a] = F.plan.in_ft[ip][i._arg2 + a];

            FrameState child;
            if(!build_proto_plan(cfp, nullptr, sample_callee_clo, &arg_fts, tracked_classes, tracked_protos, child.plan))
                return false;

            child.clo_v = target_clo_v;
            child.slot_offset = F.slot_offset + S;
            child.parent = &F;
            child.call_ip = ip;
            child.call_dst = (i.op == _OP_TAILCALL) ? 255 : (SQInteger)i._arg0;
            child.call_base_reg = i._arg2;
            child.call_nargs = i._arg3;
            child.is_tailcall = (i.op == _OP_TAILCALL);
            child.alias_parent_slot.assign(cfp->_stacksize, -1);
            child.dirty_boxed.assign(cfp->_stacksize, false);
            child.dirty_rc.assign(cfp->_stacksize, false);
            child.ret_bb = LLVMAppendBasicBlockInContext(c, fn, ("iret_" + std::to_string(depth + 1) + "_" + std::to_string(ip)).c_str());

            if(i.op == _OP_TAILCALL) {
                if(F.parent == nullptr) {
                    child.ret_uval = nullptr;
                    child.ret_box_dst = out_p;
                } else {
                    if(F.ret_uval && child.plan.ret_ft != F.plan.ret_ft) return false;
                    child.ret_uval = F.ret_uval;
                    child.ret_box_dst = F.ret_box_dst;
                }
            } else if(i._arg0 == 255) {
                child.ret_uval = nullptr;
                child.ret_box_dst = nullptr;
            } else if(is_unboxed(F.plan.out_ft[ip][i._arg0]) && child.plan.ret_ft == F.plan.out_ft[ip][i._arg0]) {
                child.ret_uval = F.uval[i._arg0];
                child.ret_box_dst = nullptr;
            } else {
                child.ret_uval = nullptr;
                child.ret_box_dst = slot_ptr(F, i._arg0);
                mark_dirty(F, i._arg0);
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
            for(SQInteger a = 0; a < i._arg3; ++a) {
                SQInteger parent_r = (a == 0 && recv_reg_override >= 0) ? recv_reg_override : (i._arg2 + a);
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
                }
            }
            for(SQInteger r = i._arg3; r < cfp->_stacksize; ++r) {
                if(child.uval[r]) LLVMBuildStore(b, integer(0), child.uval[r]);
            }

            total_inlined_insns += cfp->_ninstructions;
            active_protos.push_back(cfp);
            bool ok = emit_frame_body_inner(child, depth + 1);
            active_protos.pop_back();
            if(!ok) return false;

            LLVMPositionBuilderAtEnd(b, child.ret_bb);
            if(i.op == _OP_TAILCALL) {
                cleanup_dirty_boxed(F);
                if(F.parent == nullptr) {
                    LLVMBuildRet(b, integer(SQ_JIT_NATIVE_RETURNED));
                } else {
                    LLVMBuildBr(b, F.ret_bb);
                }
                is_tail_terminated = true;
                return true;
            }
            if(i._arg0 != 255 && is_unboxed(F.plan.out_ft[ip][i._arg0]) && !child.ret_uval) {
                auto dsp = slot_ptr(F, i._arg0);
                guard_post_unbox(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(dsp), "irt"),
                                                  LLVMConstInt(tag_ty, sq_type_of_ft(F.plan.out_ft[ip][i._arg0]), false), "irtok"), ip, i._arg0);
                store_u(i._arg0, LLVMBuildLoad2(b, word, slot_val_ptr(dsp), "irv"));
            }
            is_tail_terminated = false;
            return true;
        };

        // Main instruction lowering loop!
        for(SQInteger ip = 0; ip < N; ++ip) {
            LLVMPositionBuilderAtEnd(b, blocks[ip]);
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
                    mark_dirty(F, i._arg0);
                    copy_slot_fast(slot_ptr(F, i._arg0), ptr_const((uintptr_t)&p->_literals[i._arg1]));
                }
                break;
            case _OP_DLOAD:
                if(is_unboxed(F.plan.out_ft[ip][i._arg0])) store_u_at(ip, i._arg0, lit_bits(i._arg1));
                else { mark_dirty(F, i._arg0); copy_slot_fast(slot_ptr(F, i._arg0), ptr_const((uintptr_t)&p->_literals[i._arg1])); }
                if(is_unboxed(F.plan.out_ft[ip][i._arg2])) store_u_at(ip, i._arg2, lit_bits(i._arg3));
                else { mark_dirty(F, i._arg2); copy_slot_fast(slot_ptr(F, i._arg2), ptr_const((uintptr_t)&p->_literals[i._arg3])); }
                break;
            case _OP_LOADNULLS:
                for(SQInteger n = 0; n < i._arg1; ++n) {
                    mark_dirty(F, i._arg0 + n);
                    null_slot_fast(slot_ptr(F, i._arg0 + n));
                }
                break;
            case _OP_LOADROOT:
                mark_dirty(F, i._arg0);
                helper_call((uintptr_t)&gen_load_root, void_ty, {vm_p, slot_ptr(F, i._arg0)});
                break;
            case _OP_GETBASE:
                mark_dirty(F, i._arg0);
                helper_call((uintptr_t)&gen_get_base, void_ty, {F.clo_v, slot_ptr(F, i._arg0)});
                break;
            case _OP_MOVE: {
                FlowType sf = F.plan.in_ft[ip][i._arg1], df = F.plan.out_ft[ip][i._arg0];
                if(is_unboxed(df) && is_unboxed(sf)) store_u_at(ip, i._arg0, load_u(i._arg1));
                else if(is_unboxed(df)) {
                    auto sp = slot_ptr(F, i._arg1);
                    guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(sp), "mt"),
                                                 LLVMConstInt(tag_ty, sq_type_of_ft(df), false), "mtok"), ip);
                    store_u_at(ip, i._arg0, LLVMBuildLoad2(b, word, slot_val_ptr(sp), "mv"));
                } else if(is_unboxed(sf)) {
                    mark_dirty(F, i._arg0);
                    store_scalar_slot_fast(slot_ptr(F, i._arg0), sq_type_of_ft(sf), load_u(i._arg1));
                } else {
                    mark_dirty(F, i._arg0);
                    copy_slot_fast(slot_ptr(F, i._arg0), slot_ptr(F, i._arg1));
                }
                break;
            }
            case _OP_DMOVE: {
                auto do_m = [&](SQInteger d, SQInteger s, FlowType sf, FlowType df, bool check_rel) {
                    if(is_unboxed(df) && is_unboxed(sf)) {
                        if(check_rel) store_u_at(ip, d, load_u(s));
                        else store_u(d, load_u(s));
                    } else if(is_unboxed(df)) {
                        auto sp = slot_ptr(F, s);
                        guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(sp), "mt"),
                                                     LLVMConstInt(tag_ty, sq_type_of_ft(df), false), "mtok"), ip);
                        auto mv = LLVMBuildLoad2(b, word, slot_val_ptr(sp), "mv");
                        if(check_rel) store_u_at(ip, d, mv);
                        else store_u(d, mv);
                    } else if(is_unboxed(sf)) {
                        mark_dirty(F, d);
                        store_scalar_slot_fast(slot_ptr(F, d), sq_type_of_ft(sf), load_u(s));
                    } else {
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
                    auto get_f = [&](SQInteger reg, FlowType ft) -> LLVMValueRef {
                        if(ft == FT_FLOAT) return LLVMBuildBitCast(b, load_u(reg), real, "fl");
                        if(ft == FT_INT) return LLVMBuildSIToFP(b, load_u(reg), real, "cl");
                        auto sp = slot_ptr(F, reg);
                        auto t = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(sp), "nt");
                        auto v = LLVMBuildLoad2(b, word, slot_val_ptr(sp), "nv");
                        auto is_f = LLVMBuildICmp(b, LLVMIntEQ, t, LLVMConstInt(tag_ty, OT_FLOAT, false), "isf");
                        auto is_i = LLVMBuildICmp(b, LLVMIntEQ, t, LLVMConstInt(tag_ty, OT_INTEGER, false), "isi");
                        guard_deopt(F, LLVMBuildOr(b, is_f, is_i, "isn"), ip);
                        return LLVMBuildSelect(b, is_f, LLVMBuildBitCast(b, v, real, "fv"), LLVMBuildSIToFP(b, v, real, "iv"), "nf");
                    };
                    auto fl = get_f(i._arg2, lt), fr = get_f(i._arg1, rt);
                    LLVMValueRef res = (i.op == _OP_ADD) ? LLVMBuildFAdd(b, fl, fr, "fadd")
                                     : (i.op == _OP_SUB) ? LLVMBuildFSub(b, fl, fr, "fsub")
                                     : (i.op == _OP_MUL) ? LLVMBuildFMul(b, fl, fr, "fmul")
                                                         : LLVMBuildFDiv(b, fl, fr, "fdiv");
                    store_u(i._arg0, LLVMBuildBitCast(b, res, word, "fb"));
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
                    guard_deopt(F, LLVMBuildICmp(b, LLVMIntULT, rv, integer(64), "shr"), ip);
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
                    auto lt = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(slot_ptr(F, i._arg2)), "lt");
                    auto eq = LLVMBuildICmp(b, is_ne ? LLVMIntNE : LLVMIntEQ, lt, LLVMConstInt(tag_ty, OT_NULL, false), "nulle");
                    emit_store_scalar(ip, i._arg0, OT_BOOL, LLVMBuildZExt(b, eq, word, "nb"));
                } else if(lr == FT_BOXED && !i._arg3 && rr == FT_BOXED) {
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
                FlowType sf = F.plan.in_ft[ip][i._arg0];
                LLVMValueRef truthy;
                if(sf == FT_INT || sf == FT_BOOL) truthy = LLVMBuildICmp(b, LLVMIntNE, load_u(i._arg0), integer(0), "tn");
                else if(sf == FT_FLOAT) truthy = LLVMBuildFCmp(b, LLVMRealONE, LLVMBuildBitCast(b, load_u(i._arg0), real, "fv"), LLVMConstReal(real, 0.0), "ft");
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
                else if(sf == FT_FLOAT) truthy = LLVMBuildFCmp(b, LLVMRealONE, LLVMBuildBitCast(b, load_u(i._arg2), real, "fv"), LLVMConstReal(real, 0.0), "ft");
                else truthy = LLVMBuildICmp(b, LLVMIntNE, helper_call((uintptr_t)&gen_is_truthy, word, {slot_ptr(F, i._arg2)}), integer(0), "bt");
                auto is_short = (i.op == _OP_AND) ? LLVMBuildNot(b, truthy, "sc") : truthy;
                auto taken = LLVMAppendBasicBlockInContext(c, fn, "short");
                auto fall = LLVMAppendBasicBlockInContext(c, fn, "sfall");
                LLVMBuildCondBr(b, is_short, taken, fall);
                LLVMPositionBuilderAtEnd(b, fall);
                emit_edge_br(F, F.plan.out_ft[ip], ip + 1, blocks);
                LLVMPositionBuilderAtEnd(b, taken);
                SQInteger target = ip + 1 + i._arg1;
                std::vector<FlowType> sc_out = F.plan.out_ft[ip];
                FlowType dt = F.plan.in_ft[target][i._arg0];
                if(is_unboxed(dt) && dt == sf) {
                    store_u(i._arg0, load_u(i._arg2));
                    sc_out[i._arg0] = sf;
                } else if(is_unboxed(sf)) {
                    mark_dirty(F, i._arg0);
                    store_scalar_slot_fast(slot_ptr(F, i._arg0), sq_type_of_ft(sf), load_u(i._arg2));
                    sc_out[i._arg0] = FT_BOXED;
                } else {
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
                    auto rsp = slot_ptr(F, recv_reg);
                    guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(rsp), "rt"),
                                                 LLVMConstInt(tag_ty, OT_INSTANCE, false), "is_inst"), ip);
                    auto inst_p = LLVMBuildLoad2(b, pointer, slot_val_ptr(rsp), "inst");
                    auto cls_p = LLVMBuildLoad2(b, pointer, byte_gep(inst_p, (SQInteger)offsetof(SQInstance, _class), "cp"), "cls");
                    auto done_bb = LLVMAppendBasicBlockInContext(c, fn, "gd");
                    for(size_t k = 0; k < F.plan.member_shapes[ip].size(); ++k) {
                        const auto &ps = F.plan.member_shapes[ip][k];
                        auto hit_bb = LLVMAppendBasicBlockInContext(c, fn, "gh");
                        auto miss_bb = (k + 1 < F.plan.member_shapes[ip].size()) ? LLVMAppendBasicBlockInContext(c, fn, "gm") : get_deopt(F, ip);
                        LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, cls_p, ptr_const((uintptr_t)ps.cls), "cm"), hit_bb, miss_bb);
                        LLVMPositionBuilderAtEnd(b, hit_bb);
                        auto fsp = byte_gep(inst_p, (SQInteger)offsetof(SQInstance, _values) + ps.field_idx * (SQInteger)sizeof(SQObjectPtr), "fsp");
                        if(is_unboxed(outt)) {
                            auto ft = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(fsp), "ft");
                            guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, ft, LLVMConstInt(tag_ty, sq_type_of_ft(outt), false), "ftok"), ip);
                            store_u(i._arg0, LLVMBuildLoad2(b, word, slot_val_ptr(fsp), "fv"));
                        } else {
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
                if(!is_k) materialize_slot(F, i._arg2, F.plan.in_ft[ip][i._arg2]);
                materialize_slot(F, recv_reg, F.plan.in_ft[ip][recv_reg]);
                auto ok = helper_call((uintptr_t)&gen_get_general, word,
                                      {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(i._arg0),
                                       integer(recv_reg), integer(is_k ? i._arg1 : i._arg2), integer(is_k ? 1 : 0)});
                reload_svals();
                check_err(ok);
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
                    auto rsp = slot_ptr(F, i._arg1);
                    guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(rsp), "rt"),
                                                 LLVMConstInt(tag_ty, OT_INSTANCE, false), "is_inst"), ip);
                    auto inst_p = LLVMBuildLoad2(b, pointer, slot_val_ptr(rsp), "inst");
                    auto cls_p = LLVMBuildLoad2(b, pointer, byte_gep(inst_p, (SQInteger)offsetof(SQInstance, _class), "cp"), "cls");
                    auto done_bb = LLVMAppendBasicBlockInContext(c, fn, "sd");
                    FlowType vf = F.plan.in_ft[ip][i._arg3];
                    for(size_t k = 0; k < F.plan.member_shapes[ip].size(); ++k) {
                        const auto &ps = F.plan.member_shapes[ip][k];
                        auto hit_bb = LLVMAppendBasicBlockInContext(c, fn, "sh");
                        auto miss_bb = (k + 1 < F.plan.member_shapes[ip].size()) ? LLVMAppendBasicBlockInContext(c, fn, "sm") : get_deopt(F, ip);
                        LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, cls_p, ptr_const((uintptr_t)ps.cls), "cm"), hit_bb, miss_bb);
                        LLVMPositionBuilderAtEnd(b, hit_bb);
                        auto fsp = byte_gep(inst_p, (SQInteger)offsetof(SQInstance, _values) + ps.field_idx * (SQInteger)sizeof(SQObjectPtr), "fsp");
                        if(is_unboxed(vf)) {
                            store_scalar_slot_fast(fsp, sq_type_of_ft(vf), load_u(i._arg3));
                        } else {
                            copy_slot_fast(fsp, slot_ptr(F, i._arg3));
                        }
                        LLVMBuildBr(b, done_bb);
                        if(k + 1 < F.plan.member_shapes[ip].size()) LLVMPositionBuilderAtEnd(b, miss_bb);
                    }
                    LLVMPositionBuilderAtEnd(b, done_bb);
                    if(i._arg0 != 255) {
                        if(is_unboxed(vf)) emit_store_scalar(ip, i._arg0, sq_type_of_ft(vf), load_u(i._arg3));
                        else { mark_dirty(F, i._arg0); copy_slot_fast(slot_ptr(F, i._arg0), slot_ptr(F, i._arg3)); }
                    }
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
                if(i._arg0 != 255) mark_dirty(F, i._arg0);
                break;
            case _OP_DELETE:
                materialize_slot(F, i._arg1, F.plan.in_ft[ip][i._arg1]);
                materialize_slot(F, i._arg2, F.plan.in_ft[ip][i._arg2]);
                check_err(helper_call((uintptr_t)&gen_delete, word,
                                      {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(i._arg0),
                                       integer(i._arg1), integer(i._arg2)}));
                reload_svals();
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
                    if(i._arg1 != 255) materialize_slot(F, i._arg1, F.plan.in_ft[ip][i._arg1]);
                    if(i._arg2 != 255) materialize_slot(F, i._arg2, F.plan.in_ft[ip][i._arg2]);
                }
                check_err(helper_call((uintptr_t)&gen_newobj, word,
                                      {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(i._arg0),
                                       integer(i._arg1), integer(i._arg3)}));
                reload_svals();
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
            case _OP_INSTANCEOF:
                materialize_slot(F, i._arg1, F.plan.in_ft[ip][i._arg1]);
                materialize_slot(F, i._arg2, F.plan.in_ft[ip][i._arg2]);
                check_err(helper_call((uintptr_t)&gen_instanceof, word,
                                      {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(i._arg0),
                                       integer(i._arg1), integer(i._arg2)}));
                mark_dirty(F, i._arg0);
                if(is_unboxed(F.plan.out_ft[ip][i._arg0]))
                    store_u(i._arg0, LLVMBuildLoad2(b, word, slot_val_ptr(slot_ptr(F, i._arg0)), "iv"));
                break;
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
                mark_dirty(F, i._arg0);
                break;
            case _OP_FOREACH: {
                auto st = helper_call((uintptr_t)&gen_foreach, word,
                                      {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(i._arg0), integer(i._arg2)});
                reload_svals();
                check_err(st);
                mark_dirty(F, i._arg2);
                if(i._arg2 + 1 < S) mark_dirty(F, i._arg2 + 1);
                if(i._arg2 + 2 < S) mark_dirty(F, i._arg2 + 2);
                auto cont_or_gen = LLVMAppendBasicBlockInContext(c, fn, "fe_cg");
                auto exit_bb = LLVMAppendBasicBlockInContext(c, fn, "fe_ex");
                LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, st, integer(2), "fe_done"), exit_bb, cont_or_gen);
                LLVMPositionBuilderAtEnd(b, exit_bb);
                emit_edge_br(F, F.plan.out_ft[ip], ip + 1 + i._arg1, blocks);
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
                bool is_k = (i.op == _OP_PREPCALLK);
                materialize_slot(F, i._arg2, F.plan.in_ft[ip][i._arg2]);
                if(!is_k) materialize_slot(F, i._arg1, F.plan.in_ft[ip][i._arg1]);
                check_err(helper_call((uintptr_t)&gen_prepcall, word,
                                      {vm_p, F.clo_v, frame_sbase_i64(F), integer(ip), integer(i._arg0),
                                       integer(i._arg1), integer(i._arg2), integer(i._arg3), integer(is_k ? 1 : 0)}));
                reload_svals();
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
                    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, rt, LLVMConstInt(tag_ty, OT_STRING, false), "is"), str_bb, get_deopt(F, cs.prep_ip));
                    LLVMPositionBuilderAtEnd(b, str_bb);
                    LLVMBuildStore(b, LLVMBuildLoad2(b, word, byte_gep(rv, (SQInteger)offsetof(SQString, _len), "slp"), "sl"), lres_alloca);
                    LLVMBuildBr(b, done_bb);
                    LLVMPositionBuilderAtEnd(b, done_bb);
                    emit_store_scalar(ip, i._arg0, OT_INTEGER, LLVMBuildLoad2(b, word, lres_alloca, "lv2"));
                    break;
                }
                if(cs.kind == CallSiteSpec::CS_TOFLOAT) {
                    emit_epoch_check(F, cs.prep_ip, true);
                    FlowType rf = F.plan.in_ft[ip][cs.recv_reg];
                    if(rf == FT_INT) {
                        auto fv = LLVMBuildSIToFP(b, load_u(cs.recv_reg), real, "tf");
                        emit_store_scalar(ip, i._arg0, OT_FLOAT, LLVMBuildBitCast(b, fv, word, "tfb"));
                    } else if(rf == FT_FLOAT) {
                        emit_store_scalar(ip, i._arg0, OT_FLOAT, load_u(cs.recv_reg));
                    } else {
                        auto rsp = slot_ptr(F, cs.recv_reg);
                        guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(rsp), "tft"),
                                                     LLVMConstInt(tag_ty, OT_INTEGER, false), "tfi"), cs.prep_ip);
                        auto fv = LLVMBuildSIToFP(b, LLVMBuildLoad2(b, word, slot_val_ptr(rsp), "tfv"), real, "tf");
                        emit_store_scalar(ip, i._arg0, OT_FLOAT, LLVMBuildBitCast(b, fv, word, "tfb"));
                    }
                    break;
                }
                if(cs.kind == CallSiteSpec::CS_TOINT) {
                    emit_epoch_check(F, cs.prep_ip, true);
                    FlowType rf = F.plan.in_ft[ip][cs.recv_reg];
                    if(rf == FT_FLOAT) {
                        auto iv = LLVMBuildFPToSI(b, LLVMBuildBitCast(b, load_u(cs.recv_reg), real, "ti"), word, "tiv");
                        emit_store_scalar(ip, i._arg0, OT_INTEGER, iv);
                    } else if(rf == FT_INT) {
                        emit_store_scalar(ip, i._arg0, OT_INTEGER, load_u(cs.recv_reg));
                    } else {
                        auto rsp = slot_ptr(F, cs.recv_reg);
                        guard_deopt(F, LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, tag_ty, slot_type_ptr(rsp), "tit"),
                                                     LLVMConstInt(tag_ty, OT_FLOAT, false), "tif"), cs.prep_ip);
                        auto iv = LLVMBuildFPToSI(b, LLVMBuildBitCast(b, LLVMBuildLoad2(b, word, slot_val_ptr(rsp), "tiv"), real, "fv"), word, "ti");
                        emit_store_scalar(ip, i._arg0, OT_INTEGER, iv);
                    }
                    break;
                }
                if(cs.kind == CallSiteSpec::CS_TOSTR) {
                    emit_epoch_check(F, cs.prep_ip, true);
                    FlowType rf = F.plan.in_ft[ip][cs.recv_reg];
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
                    // Not inlined -> inline fast direct call!
                    for(SQInteger a = 0; a < i._arg3; ++a) {
                        materialize_slot(F, i._arg2 + a, F.plan.in_ft[ip][i._arg2 + a]);
                        mark_dirty(F, i._arg2 + a);
                    }
                    auto newbase = LLVMBuildAdd(b, frame_sbase_i64(F), integer(i._arg2), "nb");
                    LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_NULL, false), slot_type_ptr(call_res_alloca));
                    LLVMBuildStore(b, integer(0), slot_val_ptr(call_res_alloca));
                    emit_fast_direct_call(F, ip, cptr, newbase, i._arg3, true, cs.target_proto);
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
                            emit_deopt_sequence(F, next_ip, true, i._arg0);
                            LLVMPositionBuilderAtEnd(b, ok_bb);
                            store_u(i._arg0, rv);
                        } else {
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
                        auto miss_bb = (k + 1 < cs.targets.size()) ? LLVMAppendBasicBlockInContext(c, fn, "mcm") : get_deopt(F, cs.prep_ip);
                        LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, cls_p, ptr_const((uintptr_t)tcls), "cm"), hit_bb, miss_bb);
                        LLVMPositionBuilderAtEnd(b, hit_bb);

                        bool tail_done = false;
                        if(try_emit_inline(ip, i, tclo->_function, ptr_const((uintptr_t)tclo), tclo, cs.recv_reg, cs.prep_ip, tail_done)) {
                            if(!tail_done) {
                                all_tail_terminated = false;
                                LLVMBuildBr(b, done_bb);
                            }
                        } else {
                            // Non-inlined method target (e.g. recursive update_world or Add/Sub/Mul::eval) -> INLINE FAST DIRECT CALL!
                            mark_dirty(F, i._arg2, true);
                            copy_slot_fast(slot_ptr(F, i._arg2), rsp);
                            for(SQInteger a = 1; a < i._arg3; ++a) {
                                FlowType af = F.plan.in_ft[ip][i._arg2 + a];
                                materialize_slot(F, i._arg2 + a, af);
                                if(!is_unboxed(af)) mark_dirty(F, i._arg2 + a, true);
                            }
                            auto newbase = LLVMBuildAdd(b, frame_sbase_i64(F), integer(i._arg2), "nb");
                            LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_NULL, false), slot_type_ptr(call_res_alloca));
                            LLVMBuildStore(b, integer(0), slot_val_ptr(call_res_alloca));
                            emit_fast_direct_call(F, ip, ptr_const((uintptr_t)tclo), newbase, i._arg3, true, tclo->_function);
                            if(i.op == _OP_TAILCALL) {
                                copy_slot_fast(out_p, call_res_alloca);
                                null_slot_fast(call_res_alloca);
                                cleanup_dirty_boxed(F);
                                LLVMBuildRet(b, integer(SQ_JIT_NATIVE_RETURNED));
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
                                        emit_deopt_sequence(F, next_ip, true, i._arg0);
                                        LLVMPositionBuilderAtEnd(b, ok_bb);
                                        store_u(i._arg0, rv);
                                    } else {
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
                emit_fast_direct_call(F, ip, cptr, newbase, i._arg3, false);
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

    ensure_llvm_target();
    std::unique_ptr<GenArtifact> artifact(new GenArtifact);

    LLVMErrorRef jit_err = LLVMErrorSuccess;
    artifact->shared_jit = sqgi_llvm::get_or_create_shared_jit(sqjit_context(ss), &jit_err);
    checked(jit_err);
    LLVMOrcLLJITRef jit = artifact->shared_jit->jit;

    GenIR ir;
    LLVMContextRef c = ir.c;
    LLVMBuilderRef b = ir.b;
    auto word = LLVMInt64TypeInContext(c);
    auto i32 = LLVMInt32TypeInContext(c);
    auto i8 = LLVMInt8TypeInContext(c);
    auto real = LLVMDoubleTypeInContext(c);
    auto pointer = LLVMPointerTypeInContext(c, 0);
    auto void_ty = LLVMVoidTypeInContext(c);
    auto tag_ty = LLVMIntTypeInContext(c, (unsigned)(sizeof(SQObjectType) * 8));

    static uint64_t sym_counter = 0;
    uint64_t sid = ++sym_counter;
    std::string direct_name = "sqjit_gen_dir_" + std::to_string(sid);
    std::string wrap_name = "sqjit_gen_wrap_" + std::to_string(sid);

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
                  false, false, p->_stacksize, 0, {}};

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
        if(err) LLVMDisposeMessage(err);
        return false;
    }
    if(err) LLVMDisposeMessage(err);

    checked(artifact->shared_jit->run_o2_passes(ir.module));
    auto tsm = LLVMOrcCreateNewThreadSafeModule(ir.module, ir.thread);
    ir.module = nullptr;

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
    native->_is_general_tier = true;
    native->_requires_vm_frame = true;
    native->_stack_live_slots = p->_stacksize;
    native->_stack_storage_slots = p->_stacksize;
    return true;
}

} // namespace

SQJitCompileResult sqjit_llvm_general_compile(SQFunctionProto *p, SQObjectPtr *stack,
                                              SQClosure *closure, SQJitNative *native) {
    try {
        if(compile_general_impl(p, stack, closure, native))
            return SQJitCompileResult::Success(SQ_JIT_BACKEND_LLVM);
    } catch(const std::exception &) {
    }
    return SQJitCompileResult();
}
