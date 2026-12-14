/* Typed SSA Mid-Level IR Tier for SQGI LLVM JIT.
 *
 * Pipeline:
 *   1. Bytecode + Feedback -> Typed SSA IR with interprocedural speculative inlining
 *   2. Dominator-tree Guard Elimination, Constant/Type Folding & Field Load Forwarding
 *   3. Unified Instance + Short-Lived Table Escape Analysis & SROA (incl. in-place field reuse)
 *   4. Dead Code Elimination -> Compact SSA LLVM IR -> ORC JIT
 *
 * Falls back cleanly to sqjit_llvm_general_compile for unsupported opcodes/features.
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
#include "sqjit_ir.h"
#include "sqjit_llvm_general.h"
#include "sqjit_llvm_compare.h"
#include "sqjit_llvm_float.h"
#include "llvm_jit.h"

#include <cmath>
#include <llvm-c/Analysis.h>
#include <llvm-c/Core.h>
#include <llvm-c/Error.h>
#include <llvm-c/Target.h>

#include <algorithm>
#include <deque>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

extern int sq_stdmath_extra_kind(SQFUNCTION);

namespace {

static double ir_math_sqrt(double x) { return std::sqrt(x); }
static double ir_math_sin(double x) { return std::sin(x); }
static double ir_math_cos(double x) { return std::cos(x); }
static double ir_math_tan(double x) { return std::tan(x); }
static double ir_math_asin(double x) { return std::asin(x); }
static double ir_math_acos(double x) { return std::acos(x); }
static double ir_math_atan(double x) { return std::atan(x); }
static double ir_math_exp(double x) { return std::exp(x); }
static double ir_math_log(double x) { return std::log(x); }
static double ir_math_log10(double x) { return std::log10(x); }
static double ir_math_floor(double x) { return std::floor(x); }
static double ir_math_ceil(double x) { return std::ceil(x); }
static double ir_math_fabs(double x) { return std::fabs(x); }
static double ir_math_tanh(double x) { return std::tanh(x); }
static double ir_math_atan2(double y, double x) { return std::atan2(y, x); }
static double ir_math_pow(double x, double y) { return std::pow(x, y); }
static double ir_math_hypot(double x, double y) { return std::hypot(x, y); }

struct IRArtifact {
    std::shared_ptr<sqgi_llvm::SharedJit> shared_jit;
    LLVMOrcResourceTrackerRef rt = nullptr;
    std::vector<SQWeakRef *> tracked_classes;
    std::vector<SQWeakRef *> tracked_protos;

    ~IRArtifact() {
        for(SQWeakRef *w : tracked_classes) if(w && (--w->_uiRef == 0)) w->Release();
        for(SQWeakRef *w : tracked_protos)  if(w && (--w->_uiRef == 0)) w->Release();
        if(rt && shared_jit) {
            std::lock_guard<std::mutex> lock(shared_jit->mutex);
            if(LLVMErrorRef err = LLVMOrcResourceTrackerRemove(rt)) LLVMConsumeError(err);
            LLVMOrcReleaseResourceTracker(rt);
            rt = nullptr;
        }
    }
    static void release(void *p) { delete static_cast<IRArtifact *>(p); }
};

static SQInteger ir_fp_env_safe() {
#if defined(__x86_64__) || defined(_M_X64)
    unsigned int mxcsr = _mm_getcsr();
    return ((mxcsr & 0x6000u) == 0u && (mxcsr & 0x8040u) == 0u) ? 1 : 0;
#else
    return 1;
#endif
}

static SQInteger ir_default_len_alive(SQSharedState *ss) {
    if(!ss || sq_type(ss->_array_default_delegate) != OT_TABLE) return 0;
    SQObjectPtr v;
    if(!_table(ss->_array_default_delegate)->GetStr(_SC("len"), 3, v)) return 0;
    return (sq_type(v) == OT_NATIVECLOSURE && _nativeclosure(v)->IsLengthFor(OT_ARRAY)) ? 1 : 0;
}

static void ir_release_ref(SQRefCounted *rc) {
    if(rc) rc->Release();
}

static void ir_assign_scalar(SQObjectPtr *dst, SQInteger ot, SQInteger bits) {
    SQObject o;
    o._type = (SQObjectType)ot;
    o._unVal.raw = (SQRawObjectVal)bits;
    *dst = o;
}

static void ir_deref_copy(SQObjectPtr *dst, const SQObjectPtr *src) {
    *dst = _realval(*src);
}

static SQInstance *ir_alloc_inst(SQClass *cls) {
    return cls->CreateInstance();
}

static SQTable *ir_alloc_table(SQSharedState *ss, SQInteger ninitialsize) {
    return SQTable::Create(ss, ninitialsize);
}

static void ir_table_newslot(SQTable *tbl, SQString *key, SQObjectPtr *val) {
    SQObjectPtr k(key);
    tbl->NewSlot(k, *val);
}

static SQInteger ir_table_get(SQTable *tbl, SQString *key, SQObjectPtr *out) {
    if(!tbl || tbl->_delegate) { out->Null(); return 0; }
    SQObjectPtr k(key);
    SQObjectPtr v;
    if(tbl->Get(k, v)) { *out = _realval(v); return 1; }
    out->Null();
    return 0;
}

static SQInteger ir_class_get(SQClass *cls, SQString *key, SQObjectPtr *out) {
    if(!cls) { out->Null(); return 0; }
    SQObjectPtr k(key);
    SQObjectPtr v;
    if(cls->Get(k, v)) { *out = v; return 1; }
    out->Null();
    return 0;
}

static void ir_ensure_stack(SQVM *vm, SQInteger needed) {
    if(needed > (SQInteger)vm->_stack.size()) {
        vm->ResizeStack(needed);
    }
}

static void ir_store_slot(SQObjectPtr *dst, SQInteger tag, SQInteger raw_val) {
    SQObject o;
    o._type = (SQObjectType)tag;
    o._unVal.raw = (SQRawObjectVal)raw_val;
    *dst = o;
}

static void ir_replay_prepcall(SQVM *vm, SQInteger stackbase, SQInteger fn_reg,
                               const SQObjectPtr *recv_slot, SQString *key_str) {
    SQObjectPtr key(key_str);
    SQObjectPtr fn;
    if(sq_type(*recv_slot) == OT_INSTANCE) {
        SQClass *cls = _instance(*recv_slot)->_class;
        SQObjectPtr idx;
        if(cls->_members->Get(key, idx)) {
            if(_ismethod(idx)) fn = cls->_methods[_member_idx(idx)].val;
            else fn = _realval(_instance(*recv_slot)->_values[_member_idx(idx)]);
            vm->_stack._vals[stackbase + fn_reg] = fn;
            return;
        }
    }
    if(vm->Get(*recv_slot, key, fn, GET_FLAG_DO_NOT_RAISE_ERROR, -1)) {
        vm->_stack._vals[stackbase + fn_reg] = fn;
        return;
    }
    if(vm->ci && sq_type(vm->ci->_closure) == OT_CLOSURE) {
        SQClosure *clo = _closure(vm->ci->_closure);
        if(clo->_root && sq_type(clo->_root->_obj) == OT_TABLE) {
            if(_table(clo->_root->_obj)->Get(key, fn)) {
                vm->_stack._vals[stackbase + fn_reg] = _realval(fn);
                return;
            }
        }
    }
    if(vm->Get(vm->_roottable, key, fn, GET_FLAG_DO_NOT_RAISE_ERROR, -1)) {
        vm->_stack._vals[stackbase + fn_reg] = fn;
    }
}

static void ir_deopt_push(SQVM *vm, SQInteger callee_sbase, SQClosure *callee_clo,
                          SQInteger call_dst, SQInteger callee_ip) {
    SQFunctionProto *fp = callee_clo->_function;
    vm->EnterFrame(callee_sbase, callee_sbase + fp->_stacksize, false);
    vm->ci->_closure = callee_clo;
    vm->ci->_literals = fp->_literals;
    vm->ci->_ip = &fp->_instructions[callee_ip];
    vm->ci->_target = (call_dst == 255) ? -1 : (SQInt32)call_dst;
}

static void ir_deopt_tail(SQVM *vm, SQInteger parent_sbase, SQInteger callee_sbase,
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
    for(SQInteger r = 0; r < ss; ++r) vm->_stack._vals[parent_sbase + r] = saved[(size_t)r];
    if(last_top > vm->_top) {
        for(SQInteger k = vm->_top; k <= last_top && k < (SQInteger)vm->_stack.size(); ++k) {
            vm->_stack._vals[k].Null();
        }
    }
    vm->ci->_closure = callee_clo;
    vm->ci->_literals = fp->_literals;
    vm->ci->_ip = &fp->_instructions[callee_ip];
}

typedef SQInteger (*IRDirectFn)(SQVM *, SQClosure *, SQInteger, SQObjectPtr *);

static SQInteger ir_direct_call_epilogue(SQVM *vm, SQClosure *clo, SQInteger newbase, SQInteger nargs,
                                         SQInteger st, SQObjectPtr *out) {
    if(st == SQ_JIT_NATIVE_RETURNED) {
        vm->LeaveFrame();
        return 1;
    }
    if(st == SQ_JIT_NATIVE_ERROR) {
        vm->LeaveFrame();
        return 0;
    }
    if(st == SQ_JIT_NATIVE_SIDE_EXIT) {
        SQFunctionProto *fp = clo->_function;
        SQInteger resume_ip = _integer(*out);
        if(resume_ip != -2) vm->ci->_ip = &fp->_instructions[resume_ip];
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
        return ok ? 1 : 0;
    }
    // Cold path: SQ_JIT_NATIVE_GUARD_FAILED — preserve args across LeaveFrame() before vm->Call fallback.
    std::vector<SQObjectPtr> saved_args((size_t)nargs);
    for(SQInteger a = 0; a < nargs; ++a) saved_args[(size_t)a] = vm->_stack._vals[newbase + a];
    vm->LeaveFrame();
    for(SQInteger a = 0; a < nargs; ++a) vm->_stack._vals[newbase + a] = saved_args[(size_t)a];
    SQInteger old_top = vm->_top;
    if(vm->_top < newbase + nargs) vm->_top = newbase + nargs;
    SQObjectPtr clo_obj(clo);
    SQObjectPtr res;
    bool ok = vm->Call(clo_obj, nargs, newbase, res, SQFalse);
    vm->_top = old_top;
    if(!ok) return 0;
    *out = res;
    return 1;
}

static SQInteger ir_call_closure_direct(SQVM *vm, SQClosure *clo, SQInteger newbase,
                                        SQInteger nargs, SQObjectPtr *out) {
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
    if(!clo->_env && !fp->_bgenerator && !fp->_varparams && !vm->_debughook &&
       nargs >= min_args && nargs <= fp->_nparameters && jit && jit->_entry && jit->_entry->_direct_entry) {
        SQJitNative *nat = jit->_entry;
        SQInteger needed = newbase + fp->_stacksize + 8;
        if(needed > (SQInteger)vm->_stack.size()) vm->ResizeStack(needed);
        if(nargs < fp->_nparameters) {
            SQInteger first_def = fp->_nparameters - fp->_ndefaultparams;
            for(SQInteger p = nargs; p < fp->_nparameters; ++p) {
                vm->_stack._vals[newbase + p] = clo->_defaultparams[p - first_def];
            }
        }
        if(!vm->EnterFrame(newbase, newbase + fp->_stacksize, false)) return 0;
        vm->ci->_closure = clo;
        vm->ci->_literals = fp->_literals;
        vm->ci->_ip = fp->_instructions;
        vm->ci->_target = -1;
        IRDirectFn dfn = (IRDirectFn)nat->_direct_entry;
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
        if(st == SQ_JIT_NATIVE_SIDE_EXIT) {
            SQInteger resume_ip = _integer(*out);
            if(resume_ip != -2) vm->ci->_ip = &fp->_instructions[resume_ip];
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
            return ok ? 1 : 0;
        }
        // Cold path: SQ_JIT_NATIVE_GUARD_FAILED — preserve args across LeaveFrame() before vm->Call fallback.
        std::vector<SQObjectPtr> saved_args((size_t)nargs);
        for(SQInteger a = 0; a < nargs; ++a) saved_args[(size_t)a] = vm->_stack._vals[newbase + a];
        vm->LeaveFrame();
        for(SQInteger a = 0; a < nargs; ++a) vm->_stack._vals[newbase + a] = saved_args[(size_t)a];
    }
    SQInteger old_top = vm->_top;
    if(vm->_top < newbase + nargs) vm->_top = newbase + nargs;
    SQObjectPtr clo_obj(clo);
    SQObjectPtr res;
    bool ok = vm->Call(clo_obj, nargs, newbase, res, SQFalse);
    vm->_top = old_top;
    if(!ok) return 0;
    *out = res;
    return 1;
}

static bool is_virtualizable_class(SQClass *cls) {
    if(!cls || !cls->_locked || !cls->_all_scalar_defaults) return false;
    SQInteger nf = (SQInteger)cls->_defaultvalues.size();
    return nf >= 1 && nf <= 12;
}

// ---------------- Typed SSA Mid-Level IR ----------------

using IRVal = int32_t;
using IRBlockId = int32_t;

enum IRType : uint8_t {
    T_VOID = 0,
    T_INT,
    T_FLOAT,
    T_BOOL,
    T_PTR,
    T_BOXED
};

enum IROp : uint8_t {
    IR_NOP = 0,
    IR_K_INT,
    IR_K_FLOAT,
    IR_K_BOOL,
    IR_K_NULL,
    IR_K_PTR,
    IR_K_BOXED_LIT,
    IR_PARAM,         // imm_i = param index (T_BOXED)
    IR_LOAD_OUTER,    // args[0] = clo_ptr (T_PTR), imm_i = outer idx -> T_BOXED

    // Unbox / Box / Guard
    IR_GUARD_EPOCH,   // no args
    IR_GUARD_TRUE,    // args[0] = T_BOOL
    IR_GUARD_TAG,     // args[0] = T_BOXED, imm_i = SQObjectType -> unboxed T_INT/T_FLOAT/T_BOOL/T_PTR
    IR_GUARD_NUM_F,   // args[0] = T_BOXED -> T_FLOAT (accepts OT_FLOAT or OT_INTEGER)
    IR_GUARD_CLASS,   // args[0] = T_PTR (SQInstance*), cls = SQClass*
    IR_GUARD_CLO_PROTO, // args[0] = T_PTR (SQClosure*), imm_ptr = SQFunctionProto*
    IR_BOX,           // args[0] = T_INT/T_FLOAT/T_BOOL/T_PTR, imm_i = SQObjectType -> T_BOXED
    IR_IS_TRUTHY,     // args[0] = T_BOXED -> T_BOOL

    // Scalar ALU & Math
    IR_IADD, IR_ISUB, IR_IMUL, IR_IDIV, IR_IMOD, IR_INEG,
    IR_FADD, IR_FSUB, IR_FMUL, IR_FDIV, IR_FNEG,
    IR_ITOF, IR_FTOI,
    IR_ICMP,          // subop = LLVMIntPredicate
    IR_FCMP,          // subop = LLVMRealPredicate
    IR_FLOAT_ORDER,   // lhs, rhs, both_float. subop = CMP_LE or CMP_G
    IR_NOT,
    IR_SELECT,        // args[0]=cond(T_BOOL), args[1]=tval, args[2]=fval
    IR_MATH1,         // subop = MathOp, args[0]=T_FLOAT -> T_FLOAT
    IR_MATH2,         // subop = MathOp, args[0..1]=T_FLOAT -> T_FLOAT
    IR_FMIN, IR_FMAX,
    IR_ICLAMP, IR_FCLAMP, // three operands and result of the same numeric type
    IR_FLERP,         // args[0..2]=T_FLOAT -> T_FLOAT
    IR_ISFINITE,      // args[0]=T_FLOAT -> T_BOOL
    IR_ISNAN,         // args[0]=T_FLOAT -> T_BOOL

    // Instances & Tables
    IR_NEW_INST,      // cls = SQClass* -> T_PTR (virtualizable!)
    IR_GET_FIELD,     // args[0] = T_PTR (SQInstance*), cls = SQClass*, field_idx -> T_BOXED
    IR_SET_FIELD,     // args[0] = T_PTR (SQInstance*), args[1] = val, cls = SQClass*, field_idx
    IR_INPLACE_SET_INST, // args[0] = dst T_PTR, args[1..nf] = scalar field vals, cls = field_cls, field_idx = dst field_idx
    IR_NEW_TABLE,     // imm_i = capacity -> T_PTR (virtualizable!)
    IR_TABLE_SETK,    // args[0] = T_PTR (SQTable*), args[1] = val, key = SQString*
    IR_TABLE_GETK,    // args[0] = T_PTR (SQTable*), key = SQString* -> T_BOXED
    IR_CLASS_GETK,    // args[0] = T_PTR (SQClass*), key = SQString* -> T_BOXED
    IR_INSTANCEOF,    // args[0] = lhs (T_PTR or T_BOXED), args[1] = rhs_cls (T_BOXED or T_PTR) -> T_BOOL
    IR_EQ_NULL,       // args[0] = T_BOXED, subop = is_ne -> T_BOOL
    IR_TYPEOF_IS,     // args[0] = T_BOXED, imm_i = expected SQObjectType, subop = is_ne -> T_BOOL

    // Arrays
    IR_ARR_LEN,       // args[0] = T_PTR (SQArray*) -> T_INT
    IR_ARR_GET,       // args[0] = T_PTR (SQArray*), args[1] = T_INT -> T_BOXED

    // Calls
    IR_CALL_DIRECT,   // args[0] = clo_ptr (T_PTR), args[1..] = boxed args, imm_ptr = SQFunctionProto* -> T_BOXED

    // Control Flow
    IR_PHI,           // args = values, phi_preds = predecessor blocks
    IR_BR,            // succ0 = target block
    IR_CONDBR,        // args[0] = T_BOOL, succ0 = true block, succ1 = false block
    IR_RET,           // args[0] = return val (T_BOXED or -1 for null)
    IR_DEOPT          // deopt_id
};

enum IRMathOp : int {
    IRM_SQRT = 1, IRM_SIN, IRM_COS, IRM_TAN, IRM_ASIN, IRM_ACOS, IRM_ATAN,
    IRM_EXP, IRM_LOG, IRM_LOG10, IRM_FLOOR, IRM_CEIL, IRM_FABS, IRM_TANH,
    IRM_ATAN2, IRM_POW, IRM_HYPOT
};

struct IRInst {
    IRVal id = -1;
    IROp op = IR_NOP;
    IRType ty = T_VOID;
    IRBlockId bb = -1;
    std::vector<IRVal> args;
    std::vector<IRBlockId> phi_preds;
    SQInteger imm_i = 0;
    SQFloat imm_f = 0.0;
    uintptr_t imm_ptr = 0;
    SQClass *cls = nullptr;
    std::vector<SQClass *> extra_cls;
    SQString *key = nullptr;
    SQInteger field_idx = -1;
    int subop = 0;
    int32_t deopt_id = -1;
    IRBlockId succ0 = -1, succ1 = -1;
    bool dead = false;
};

struct VirtualObjDeopt {
    IRVal alloc_val = -1;
    bool is_table = false;
    SQClass *cls = nullptr;
    std::vector<IRVal> field_vals;          // for SQInstance: 0..nf-1
    std::vector<std::pair<SQString *, IRVal>> table_entries; // for SQTable
};

struct PendingPrepDeopt {
    SQInteger fn_reg = 255;
    IRVal recv_val = -1;
    SQString *key = nullptr;
};

struct DeoptFrame {
    SQFunctionProto *proto = nullptr;
    IRVal clo_val = -1;       // T_PTR
    SQInteger ip = 0;
    SQInteger call_dst = 255;
    bool is_tailcall = false;
    std::vector<std::pair<SQInteger, IRVal>> regs; // (reg, IRVal)
    std::vector<PendingPrepDeopt> pending_preps;
};

struct DeoptInfo {
    std::vector<DeoptFrame> frames;
    std::vector<VirtualObjDeopt> virtual_objs;
};

struct IRBlock {
    IRBlockId id = -1;
    std::vector<IRVal> insns;
    std::vector<IRBlockId> preds;
    std::vector<IRBlockId> succs;
    IRBlockId idom = -1;
    std::vector<IRBlockId> dom_children;
    bool sealed = false;
    bool terminated = false;
    bool reachable = false;
};

struct IRFunc {
    SQFunctionProto *root_proto = nullptr;
    SQSharedState *ss = nullptr;
    SQUnsignedInteger compiled_epoch = 0;
    bool needs_epoch = false;
    bool needs_default_len = false;
    SQNativeClosure *expected_len_clo = nullptr;
    bool uses_float = false;
    std::vector<SQClass *> tracked_classes;
    std::vector<SQFunctionProto *> tracked_protos;
    std::vector<IRBlock> blocks;
    std::vector<IRInst> insts;
    std::vector<DeoptInfo> deopts;
    std::unordered_map<IRVal, SQClass *> alloc_cls; // for NEW_INST

    IRBlockId new_block() {
        IRBlockId id = (IRBlockId)blocks.size();
        IRBlock blk;
        blk.id = id;
        blocks.push_back(std::move(blk));
        return id;
    }

    IRVal emit(IRBlockId bb, IROp op, IRType ty, std::initializer_list<IRVal> args = {}, int32_t deopt_id = -1) {
        IRVal id = (IRVal)insts.size();
        IRInst ins;
        ins.id = id;
        ins.op = op;
        ins.ty = ty;
        ins.bb = bb;
        ins.args.assign(args.begin(), args.end());
        ins.deopt_id = deopt_id;
        insts.push_back(std::move(ins));
        blocks[bb].insns.push_back(id);
        return id;
    }

    IRVal emit_phi(IRBlockId bb, IRType ty) {
        IRVal id = (IRVal)insts.size();
        IRInst ins;
        ins.id = id;
        ins.op = IR_PHI;
        ins.ty = ty;
        ins.bb = bb;
        insts.push_back(std::move(ins));
        // Insert PHIs at start of block
        auto &v = blocks[bb].insns;
        size_t pos = 0;
        while(pos < v.size() && insts[v[pos]].op == IR_PHI) ++pos;
        v.insert(v.begin() + pos, id);
        return id;
    }

    void add_edge(IRBlockId from, IRBlockId to) {
        blocks[from].succs.push_back(to);
        blocks[to].preds.push_back(from);
    }

    void track_class(SQClass *c) {
        if(!c) return;
        for(SQClass *x : tracked_classes) if(x == c) return;
        tracked_classes.push_back(c);
    }

    void track_proto(SQFunctionProto *p) {
        if(!p) return;
        for(SQFunctionProto *x : tracked_protos) if(x == p) return;
        tracked_protos.push_back(p);
    }
};

// ---------------- Braun et al. SSA Variable Tracker ----------------

struct SSAVars {
    IRFunc &F;
    // var_id -> (bb -> IRVal)
    std::vector<std::unordered_map<IRBlockId, IRVal>> defs;
    // bb -> list of (var_id, phi_val) waiting for block to be sealed
    std::unordered_map<IRBlockId, std::vector<std::pair<int32_t, IRVal>>> incomplete_phis;
    std::vector<IRType> var_types;

    explicit SSAVars(IRFunc &f) : F(f) {}

    int32_t new_var(IRType ty = T_BOXED) {
        int32_t v = (int32_t)defs.size();
        defs.emplace_back();
        var_types.push_back(ty);
        return v;
    }

    void write_var(int32_t var, IRBlockId bb, IRVal val) {
        defs[var][bb] = val;
    }

    IRVal read_var(int32_t var, IRBlockId bb) {
        auto it = defs[var].find(bb);
        if(it != defs[var].end()) return it->second;
        return read_var_recursive(var, bb);
    }

    IRVal read_var_recursive(int32_t var, IRBlockId bb) {
        IRVal val = -1;
        if(!F.blocks[bb].sealed) {
            val = F.emit_phi(bb, var_types[var]);
            incomplete_phis[bb].push_back({var, val});
        } else if(F.blocks[bb].preds.size() == 1) {
            val = read_var(var, F.blocks[bb].preds[0]);
        } else {
            val = F.emit_phi(bb, var_types[var]);
            write_var(var, bb, val);
            val = add_phi_operands(var, val, bb);
        }
        write_var(var, bb, val);
        return val;
    }

    IRVal add_phi_operands(int32_t var, IRVal phi_id, IRBlockId bb) {
        for(IRBlockId pred : F.blocks[bb].preds) {
            IRVal v = read_var(var, pred);
            F.insts[phi_id].args.push_back(v);
            F.insts[phi_id].phi_preds.push_back(pred);
        }
        return try_remove_trivial_phi(phi_id);
    }

    IRVal try_remove_trivial_phi(IRVal phi_id) {
        IRVal same = -1;
        for(IRVal op : F.insts[phi_id].args) {
            if(op == same || op == phi_id) continue;
            if(same != -1) return phi_id;
            same = op;
        }
        if(same == -1) return phi_id;
        F.insts[phi_id].dead = true;
        // Replace references to phi_id in defs & incomplete_phis
        for(auto &m : defs) {
            for(auto &kv : m) if(kv.second == phi_id) kv.second = same;
        }
        for(auto &ins : F.insts) {
            if(ins.dead || ins.id == phi_id) continue;
            for(IRVal &a : ins.args) if(a == phi_id) a = same;
        }
        for(auto &di : F.deopts) {
            for(auto &df : di.frames) {
                if(df.clo_val == phi_id) df.clo_val = same;
                for(auto &rv : df.regs) if(rv.second == phi_id) rv.second = same;
                for(auto &pp : df.pending_preps) if(pp.recv_val == phi_id) pp.recv_val = same;
            }
            for(auto &vo : di.virtual_objs) {
                if(vo.alloc_val == phi_id) vo.alloc_val = same;
                for(IRVal &fv : vo.field_vals) if(fv == phi_id) fv = same;
                for(auto &te : vo.table_entries) if(te.second == phi_id) te.second = same;
            }
        }
        return same;
    }

    void seal_block(IRBlockId bb) {
        if(F.blocks[bb].sealed) return;
        F.blocks[bb].sealed = true;
        auto it = incomplete_phis.find(bb);
        if(it != incomplete_phis.end()) {
            auto list = std::move(it->second);
            incomplete_phis.erase(it);
            for(auto &vp : list) {
                add_phi_operands(vp.first, vp.second, bb);
            }
        }
    }
};

// ---------------- Pass 1: Bytecode -> Typed SSA IR + Inliner ----------------

static bool ir_proto_opcodes_ok(SQFunctionProto *fp) {
    if(!fp || fp->_bgenerator || fp->_varparams || fp->_ninstructions <= 0 || fp->_ninstructions > 256) return false;
    for(SQInteger ip = 0; ip < fp->_ninstructions; ++ip) {
        switch(fp->_instructions[ip].op) {
        case _OP_LINE: case _OP_LOAD: case _OP_DLOAD: case _OP_LOADINT:
        case _OP_LOADFLOAT: case _OP_LOADBOOL: case _OP_LOADNULLS:
        case _OP_MOVE: case _OP_DMOVE: case _OP_GETOUTER:
        case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD:
        case _OP_NEG: case _OP_NOT: case _OP_EQ: case _OP_NE: case _OP_CMP:
        case _OP_JCMP: case _OP_JZ: case _OP_JMP: case _OP_AND: case _OP_OR:
        case _OP_INCL: case _OP_PINCL:
        case _OP_GETK: case _OP_GET: case _OP_SET: case _OP_COMPARITH:
        case _OP_NEWOBJ: case _OP_NEWSLOT: case _OP_INSTANCEOF: case _OP_TYPEOF:
        case _OP_FOREACH: case _OP_POSTFOREACH:
        case _OP_PREPCALLK: case _OP_PREPCALL: case _OP_CALL: case _OP_TAILCALL:
        case _OP_RETURN:
            break;
        default:
            return false;
        }
    }
    return true;
}

static int ir_match_native_math(SQNativeClosure *nc, SQInteger nargs, bool &is_extra_special) {
    is_extra_special = false;
    if(!nc || nc->_env || !nc->_function) return 0;
    if(const SQNativeMathSpec *ms = sq_native_math_spec(nc->_function)) {
        if(ms->nargs + 1 != nargs) return 0;
        switch(ms->kind) {
        case SQ_NATIVE_MATH_SQRT:  return IRM_SQRT;
        case SQ_NATIVE_MATH_SIN:   return IRM_SIN;
        case SQ_NATIVE_MATH_COS:   return IRM_COS;
        case SQ_NATIVE_MATH_TAN:   return IRM_TAN;
        case SQ_NATIVE_MATH_ASIN:  return IRM_ASIN;
        case SQ_NATIVE_MATH_ACOS:  return IRM_ACOS;
        case SQ_NATIVE_MATH_ATAN:  return IRM_ATAN;
        case SQ_NATIVE_MATH_EXP:   return IRM_EXP;
        case SQ_NATIVE_MATH_LOG:   return IRM_LOG;
        case SQ_NATIVE_MATH_LOG10: return IRM_LOG10;
        case SQ_NATIVE_MATH_FLOOR: return IRM_FLOOR;
        case SQ_NATIVE_MATH_CEIL:  return IRM_CEIL;
        case SQ_NATIVE_MATH_FABS:  return IRM_FABS;
        case SQ_NATIVE_MATH_ATAN2: return IRM_ATAN2;
        case SQ_NATIVE_MATH_POW:   return IRM_POW;
        default: return 0;
        }
    }
    int ek = sq_stdmath_extra_kind(nc->_function);
    if(ek <= 0) return 0;
    // 1=abs, 2=min, 3=max, 4=clamp, 5=lerp, 6=deg2rad, 7=rad2deg, 8=tanh, 9=hypot, 10=isfinite, 11=isnan
    SQInteger exp_n = (ek == 1 || ek == 6 || ek == 7 || ek == 8 || ek == 10 || ek == 11) ? 2
                    : (ek == 2 || ek == 3 || ek == 9) ? 3
                    : (ek == 4 || ek == 5) ? 4 : -1;
    if(exp_n != nargs) return 0;
    if(ek == 8) return IRM_TANH;
    if(ek == 9) return IRM_HYPOT;
    is_extra_special = true;
    return ek;
}

struct IRBuilder {
    IRFunc &F;
    SSAVars ssa;
    static constexpr SQInteger MAX_INLINE_DEPTH = 8;
    static constexpr SQInteger MAX_CALLEE_INSNS = 65;
    static constexpr size_t    MAX_IR_NODES     = 8000;

    struct ActiveFrame {
        SQFunctionProto *proto = nullptr;
        SQClosure *sample_clo = nullptr;
        IRVal clo_val = -1;
        SQBytecodeAnalysis analysis;
        std::vector<int32_t> reg_vars; // bytecode reg -> SSAVars id
        struct LivePrep { SQInteger prep_ip = -1; IRVal recv_val = -1; SQString *key = nullptr; };
        std::unordered_map<SQInteger, LivePrep> prep_map;
        SQInteger cur_ip = 0;
        SQInteger call_dst = 255;
        bool is_tailcall = false;
        IRBlockId ret_bb = -1;
        int32_t ret_var = -1;
    };

    std::deque<ActiveFrame> stack_frames;
    std::vector<SQFunctionProto *> active_protos;
    const char *fail_reason = nullptr;
    SQInteger fail_ip = -1;
    SQInteger fail_op = -1;
    const char *fail_proto = nullptr;

    bool bail(const char *reason, SQInteger ip, SQFunctionProto *fp) {
        if(!fail_reason) {
            fail_reason = reason;
            fail_ip = ip;
            fail_op = (ip >= 0 && fp && ip < fp->_ninstructions) ? (SQInteger)fp->_instructions[ip].op : -1;
            fail_proto = (fp && sq_type(fp->_name) == OT_STRING) ? _stringval(fp->_name) : "<anon>";
        }
        return false;
    }

    explicit IRBuilder(IRFunc &f) : F(f), ssa(f) {}

    IRVal emit_k_int(IRBlockId bb, SQInteger v) {
        IRVal id = F.emit(bb, IR_K_INT, T_INT);
        F.insts[id].imm_i = v;
        return id;
    }
    IRVal emit_k_float(IRBlockId bb, SQFloat v) {
        F.uses_float = true;
        IRVal id = F.emit(bb, IR_K_FLOAT, T_FLOAT);
        F.insts[id].imm_f = v;
        return id;
    }
    IRVal emit_k_bool(IRBlockId bb, bool v) {
        IRVal id = F.emit(bb, IR_K_BOOL, T_BOOL);
        F.insts[id].imm_i = v ? 1 : 0;
        return id;
    }
    IRVal emit_k_null(IRBlockId bb) {
        return F.emit(bb, IR_K_NULL, T_BOXED);
    }
    IRVal emit_k_ptr(IRBlockId bb, uintptr_t p) {
        IRVal id = F.emit(bb, IR_K_PTR, T_PTR);
        F.insts[id].imm_ptr = p;
        return id;
    }
    IRVal emit_box(IRBlockId bb, IRVal v, SQObjectType ot) {
        if(F.insts[v].ty == T_BOXED) return v;
        IRVal id = F.emit(bb, IR_BOX, T_BOXED, {v});
        F.insts[id].imm_i = (SQInteger)ot;
        return id;
    }

    int32_t snapshot_deopt(IRBlockId bb, SQInteger leaf_ip, SQInteger skip_reg = -1) {
        DeoptInfo info;
        for(size_t k = 0; k < stack_frames.size(); ++k) {
            auto &af = stack_frames[k];
            bool is_leaf = (k + 1 == stack_frames.size());
            SQInteger fip = is_leaf ? leaf_ip : (af.cur_ip + 1 < af.proto->_ninstructions ? af.cur_ip + 1 : af.cur_ip);
            SQInteger fskip = is_leaf ? skip_reg : stack_frames[k + 1].call_dst;
            DeoptFrame df;
            df.proto = af.proto;
            df.clo_val = af.clo_val;
            df.ip = fip;
            df.call_dst = af.call_dst;
            df.is_tailcall = af.is_tailcall;
            const SQSlotSet &live = af.analysis.live_in[fip];
            for(SQInteger r = 0; r < af.proto->_stacksize; ++r) {
                if(r == fskip) continue;
                if(live.test(r) || (k == 0 && r < af.proto->_nparameters)) {
                    df.regs.push_back({r, ssa.read_var(af.reg_vars[r], bb)});
                }
            }
            for(const auto &pkv : af.prep_map) {
                if(pkv.second.prep_ip < fip && pkv.second.key) {
                    PendingPrepDeopt ppd;
                    ppd.fn_reg = pkv.first;
                    ppd.recv_val = pkv.second.recv_val;
                    ppd.key = pkv.second.key;
                    df.pending_preps.push_back(ppd);
                }
            }
            info.frames.push_back(std::move(df));
        }
        int32_t did = (int32_t)F.deopts.size();
        F.deopts.push_back(std::move(info));
        return did;
    }

    IRVal emit_deopt_term(IRBlockId bb, SQInteger ip) {
        int32_t did = snapshot_deopt(bb, ip);
        F.blocks[bb].terminated = true;
        return F.emit(bb, IR_DEOPT, T_VOID, {}, did);
    }

    bool is_known_float(IRVal v) const {
        const IRInst &ins = F.insts[v];
        return ins.ty == T_FLOAT || (ins.op == IR_BOX && ins.imm_i == OT_FLOAT);
    }

    bool is_known_int(IRVal v) const {
        const IRInst &ins = F.insts[v];
        return ins.ty == T_INT || (ins.op == IR_BOX && ins.imm_i == OT_INTEGER);
    }

    IRVal ensure_float_strict(IRBlockId bb, IRVal v, int32_t deopt_id) {
        F.uses_float = true;
        const IRInst &ins = F.insts[v];
        if(ins.ty == T_FLOAT) return v;
        if(ins.op == IR_BOX && ins.imm_i == OT_FLOAT) return ins.args[0];
        IRVal id = F.emit(bb, IR_GUARD_TAG, T_FLOAT, {v}, deopt_id);
        F.insts[id].imm_i = OT_FLOAT;
        return id;
    }

    // Soundness: binary float arithmetic/comparison is only valid when at least
    // one operand is OT_FLOAT at runtime. If both are OT_INTEGER, Squirrel uses
    // exact 64-bit integer arithmetic/comparison (preserving int type and >53-bit precision).
    std::pair<IRVal, IRVal> ensure_float_pair(IRBlockId bb, IRVal lv, IRVal rv,
                                              uint16_t lt, uint16_t rt, int32_t deopt_id) {
        if(is_known_float(lv) || is_known_float(rv)) {
            return {ensure_float(bb, lv, deopt_id), ensure_float(bb, rv, deopt_id)};
        }
        if(is_known_int(lv) || rt == SQ_FB_FLOAT) {
            return {ensure_float(bb, lv, deopt_id), ensure_float_strict(bb, rv, deopt_id)};
        }
        if(is_known_int(rv) || lt == SQ_FB_FLOAT) {
            return {ensure_float_strict(bb, lv, deopt_id), ensure_float(bb, rv, deopt_id)};
        }
        IRVal lf_is = F.emit(bb, IR_TYPEOF_IS, T_BOOL, {lv});
        F.insts[lf_is].imm_i = OT_FLOAT;
        IRVal rf_is = F.emit(bb, IR_TYPEOF_IS, T_BOOL, {rv});
        F.insts[rf_is].imm_i = OT_FLOAT;
        IRVal either = F.emit(bb, IR_SELECT, T_BOOL, {lf_is, emit_k_bool(bb, true), rf_is});
        F.emit(bb, IR_GUARD_TRUE, T_VOID, {either}, deopt_id);
        return {ensure_float(bb, lv, deopt_id), ensure_float(bb, rv, deopt_id)};
    }

    IRVal ensure_float(IRBlockId bb, IRVal v, int32_t deopt_id) {
        F.uses_float = true;
        const IRInst &ins = F.insts[v];
        if(ins.ty == T_FLOAT) return v;
        if(ins.ty == T_INT) return F.emit(bb, IR_ITOF, T_FLOAT, {v});
        if(ins.op == IR_BOX) {
            if(ins.imm_i == OT_FLOAT) return ins.args[0];
            if(ins.imm_i == OT_INTEGER) return F.emit(bb, IR_ITOF, T_FLOAT, {ins.args[0]});
        }
        return F.emit(bb, IR_GUARD_NUM_F, T_FLOAT, {v}, deopt_id);
    }

    IRVal ensure_int(IRBlockId bb, IRVal v, int32_t deopt_id) {
        const IRInst &ins = F.insts[v];
        if(ins.ty == T_INT) return v;
        if(ins.op == IR_BOX && ins.imm_i == OT_INTEGER) return ins.args[0];
        IRVal id = F.emit(bb, IR_GUARD_TAG, T_INT, {v}, deopt_id);
        F.insts[id].imm_i = OT_INTEGER;
        return id;
    }

    IRVal ensure_ptr(IRBlockId bb, IRVal v, SQObjectType ot, int32_t deopt_id) {
        const IRInst &ins = F.insts[v];
        if(ins.ty == T_PTR) return v;
        if(ins.op == IR_BOX && ins.imm_i == (SQInteger)ot) return ins.args[0];
        IRVal id = F.emit(bb, IR_GUARD_TAG, T_PTR, {v}, deopt_id);
        F.insts[id].imm_i = (SQInteger)ot;
        return id;
    }

    IRVal ensure_bool(IRBlockId bb, IRVal v) {
        const IRInst &ins = F.insts[v];
        if(ins.ty == T_BOOL) return v;
        if(ins.op == IR_BOX && ins.imm_i == OT_BOOL) return ins.args[0];
        if(ins.op == IR_BOX && ins.imm_i == OT_INTEGER) {
            IRVal c = F.emit(bb, IR_ICMP, T_BOOL, {ins.args[0], emit_k_int(bb, 0)});
            F.insts[c].subop = LLVMIntNE;
            return c;
        }
        if(ins.op == IR_BOX && ins.imm_i == OT_FLOAT) {
            IRVal c = F.emit(bb, IR_FCMP, T_BOOL, {ins.args[0], emit_k_float(bb, 0.0)});
            F.insts[c].subop = LLVMRealUNE;
            return c;
        }
        if(ins.op == IR_BOX && (ins.imm_i == OT_INSTANCE || ins.imm_i == OT_TABLE || ins.imm_i == OT_ARRAY)) {
            return emit_k_bool(bb, true);
        }
        if(ins.op == IR_K_NULL) return emit_k_bool(bb, false);
        return F.emit(bb, IR_IS_TRUTHY, T_BOOL, {v});
    }

    bool find_const_string_key(SQFunctionProto *fp, const SQBytecodeAnalysis &an,
                               SQInteger ip, SQInteger key_reg, SQString *&out_str) {
        if(fp->_instructions[ip].op == _OP_GETK) {
            SQInteger lidx = fp->_instructions[ip]._arg1;
            if(lidx >= 0 && lidx < fp->_nliterals && sq_type(fp->_literals[lidx]) == OT_STRING) {
                out_str = _string(fp->_literals[lidx]);
                return true;
            }
            return false;
        }
        for(SQInteger cur = ip - 1; cur >= 0; --cur) {
            if(an.leaders[cur + 1]) return false;
            if(an.facts[cur].writes.test(key_reg)) {
                const auto &ci = fp->_instructions[cur];
                if(ci.op == _OP_LOAD && ci._arg0 == key_reg && ci._arg1 >= 0 && ci._arg1 < fp->_nliterals &&
                   sq_type(fp->_literals[ci._arg1]) == OT_STRING) {
                    out_str = _string(fp->_literals[ci._arg1]);
                    return true;
                }
                if(ci.op == _OP_DLOAD) {
                    if(ci._arg2 == key_reg && ci._arg3 >= 0 && ci._arg3 < fp->_nliterals && sq_type(fp->_literals[ci._arg3]) == OT_STRING) {
                        out_str = _string(fp->_literals[ci._arg3]);
                        return true;
                    }
                    if(ci._arg0 == key_reg && ci._arg1 >= 0 && ci._arg1 < fp->_nliterals && sq_type(fp->_literals[ci._arg1]) == OT_STRING) {
                        out_str = _string(fp->_literals[ci._arg1]);
                        return true;
                    }
                }
                return false;
            }
        }
        return false;
    }

    bool find_const_string_key_ssa(SQFunctionProto *fp, const SQBytecodeAnalysis &an,
                                   SQInteger ip, SQInteger key_reg, IRVal key_val, SQString *&out_str) {
        if(find_const_string_key(fp, an, ip, key_reg, out_str)) return true;
        if(key_val >= 0 && key_val < (IRVal)F.insts.size() && F.insts[key_val].op == IR_K_BOXED_LIT) {
            const SQObjectPtr *lit = (const SQObjectPtr *)(uintptr_t)F.insts[key_val].imm_ptr;
            if(lit && sq_type(*lit) == OT_STRING) {
                out_str = _string(*lit);
                return true;
            }
        }
        return false;
    }

    bool can_inline(SQFunctionProto *cfp, SQInteger depth) {
        if(depth >= MAX_INLINE_DEPTH || !cfp) return false;
        if(cfp->_ninstructions > MAX_CALLEE_INSNS || !ir_proto_opcodes_ok(cfp)) return false;
        if(F.insts.size() >= 4000) return false;
        if(F.insts.size() >= 2000 && cfp->_ninstructions > 80) return false;
        if(F.insts.size() >= 800 && cfp->_ninstructions > 150) return false;
        for(SQFunctionProto *ap : active_protos) if(ap == cfp) return false;
        return true;
    }

    bool emit_frame(SQFunctionProto *fp, SQClosure *sample_clo, IRVal clo_val,
                    const std::vector<IRVal> &param_vals, IRBlockId entry_bb,
                    IRBlockId ret_bb, int32_t ret_var, SQInteger call_dst, bool is_tailcall,
                    SQInteger depth, SQClass *known_ctor_cls = nullptr, IRVal known_ctor_inst = -1) {
        if(!ir_proto_opcodes_ok(fp)) return false;
        if(F.insts.size() >= MAX_IR_NODES) return false;

        SQInteger N = fp->_ninstructions;
        SQInteger S = fp->_stacksize;
        ActiveFrame af;
        af.proto = fp;
        af.sample_clo = sample_clo;
        af.clo_val = clo_val;
        if(!af.analysis.Build(fp->_instructions, N, S)) return false;
        if(depth == 0) {
            for(SQInteger ip = 0; ip < N; ++ip) {
                for(SQInteger r = 0; r < fp->_nparameters; ++r) {
                    if(af.analysis.facts[ip].writes.test(r)) return false;
                }
            }
        }
        af.call_dst = call_dst;
        af.is_tailcall = is_tailcall;
        af.ret_bb = ret_bb;
        af.ret_var = ret_var;
        af.reg_vars.resize(S);
        for(SQInteger r = 0; r < S; ++r) af.reg_vars[r] = ssa.new_var(T_BOXED);

        IRVal knull = emit_k_null(entry_bb);
        for(SQInteger r = 0; r < S; ++r) {
            if(r == 0 && known_ctor_inst >= 0) {
                ssa.write_var(af.reg_vars[0], entry_bb, emit_box(entry_bb, known_ctor_inst, OT_INSTANCE));
            } else if(r < (SQInteger)param_vals.size()) {
                ssa.write_var(af.reg_vars[r], entry_bb, param_vals[r]);
            } else {
                ssa.write_var(af.reg_vars[r], entry_bb, knull);
            }
        }

        // Compute CFG predecessors & back-edges so we know when to seal each bytecode block!
        std::vector<SQInteger> pred_rem(N, 0);
        std::vector<bool> is_loop_hdr(N, false);
        for(SQInteger ip = 0; ip < N; ++ip) {
            const auto &f = af.analysis.facts[ip];
            if(f.fallthrough && ip + 1 < N) pred_rem[ip + 1]++;
            if(f.target >= 0 && f.target < N) {
                pred_rem[f.target]++;
                if(f.target <= ip) is_loop_hdr[f.target] = true;
            }
            if(fp->_instructions[ip].op == _OP_FOREACH && ip + 2 < N) pred_rem[ip + 2]++;
        }

        std::vector<IRBlockId> ip_bb(N, -1);
        for(SQInteger ip = 0; ip < N; ++ip) {
            if(ip == 0 || af.analysis.leaders[ip]) ip_bb[ip] = F.new_block();
        }
        F.add_edge(entry_bb, ip_bb[0]);
        IRVal entry_br = F.emit(entry_bb, IR_BR, T_VOID);
        F.insts[entry_br].succ0 = ip_bb[0];
        F.blocks[entry_bb].terminated = true;

        // Pre-scan PREPCALLK -> CALL/TAILCALL pairs for elision!
        SQJitFeedback *fb = fp->_jit ? fp->_jit->_feedback : nullptr;
        std::vector<bool> skip_prep(N, false);
        struct PrepInfo { SQInteger prep_ip = -1; SQInteger recv_reg = -1; SQString *key = nullptr; };
        std::vector<PrepInfo> call_prep(N);
        for(SQInteger ip = 0; ip < N; ++ip) {
            const auto &i = fp->_instructions[ip];
            if(i.op != _OP_CALL && i.op != _OP_TAILCALL) continue;
            for(SQInteger p = ip - 1; p >= 0; --p) {
                if(af.analysis.leaders[p + 1]) break;
                if(af.analysis.facts[p].writes.test(i._arg1)) {
                    const auto &pi = fp->_instructions[p];
                    if(pi.op == _OP_PREPCALLK && pi._arg0 == i._arg1 && pi._arg3 == i._arg2 &&
                       pi._arg0 != pi._arg3 && pi._arg1 >= 0 && pi._arg1 < fp->_nliterals &&
                       sq_type(fp->_literals[pi._arg1]) == OT_STRING) {
                        bool safe = true;
                        for(SQInteger k = p + 1; k < ip; ++k) {
                            if(af.analysis.facts[k].writes.test(pi._arg2) || af.analysis.facts[k].writes.test(pi._arg3) ||
                               (af.analysis.facts[k].effects & (SQ_BC_CALL | SQ_BC_MUTATE | SQ_BC_OUTER))) {
                                safe = false; break;
                            }
                        }
                        if(safe) {
                            call_prep[ip].prep_ip = p;
                            call_prep[ip].recv_reg = pi._arg2;
                            call_prep[ip].key = _string(fp->_literals[pi._arg1]);
                        }
                    }
                    break;
                }
                if(af.analysis.facts[p].writes.test(i._arg2)) break;
            }
        }

        // Pre-scan TYPEOF + EQ/NE patterns
        struct TypeofEq { SQInteger src_reg = -1; SQObjectType eot = (SQObjectType)0; };
        std::vector<TypeofEq> typeof_eq(N);
        for(SQInteger ip = 0; ip + 1 < N; ++ip) {
            const auto &ti = fp->_instructions[ip];
            if(ti.op != _OP_TYPEOF) continue;
            SQInteger cmp_ip = ip + 1;
            while(cmp_ip < N && !af.analysis.leaders[cmp_ip] && fp->_instructions[cmp_ip].op == _OP_LINE) ++cmp_ip;
            if(cmp_ip < N && !af.analysis.leaders[cmp_ip]) {
                const auto &ci = fp->_instructions[cmp_ip];
                if((ci.op == _OP_EQ || ci.op == _OP_NE) && ci._arg3 && ci._arg2 == ti._arg0 &&
                   ci._arg1 >= 0 && ci._arg1 < fp->_nliterals && sq_type(fp->_literals[ci._arg1]) == OT_STRING &&
                   (ci._arg0 == ti._arg0 || !af.analysis.live_in[cmp_ip + 1].test(ti._arg0))) {
                    const SQChar *s = _stringval(fp->_literals[ci._arg1]);
                    SQObjectType eot = (SQObjectType)0;
                    if(scstrcmp(s, _SC("integer")) == 0) eot = OT_INTEGER;
                    else if(scstrcmp(s, _SC("float")) == 0) eot = OT_FLOAT;
                    else if(scstrcmp(s, _SC("bool")) == 0) eot = OT_BOOL;
                    else if(scstrcmp(s, _SC("null")) == 0) eot = OT_NULL;
                    else if(scstrcmp(s, _SC("string")) == 0) eot = OT_STRING;
                    else if(scstrcmp(s, _SC("array")) == 0) eot = OT_ARRAY;
                    else if(scstrcmp(s, _SC("table")) == 0) eot = OT_TABLE;
                    else if(scstrcmp(s, _SC("instance")) == 0) eot = OT_INSTANCE;
                    else if(scstrcmp(s, _SC("class")) == 0) eot = OT_CLASS;
                    if(eot != (SQObjectType)0) {
                        typeof_eq[cmp_ip].src_reg = ti._arg1;
                        typeof_eq[cmp_ip].eot = eot;
                        skip_prep[ip] = true;
                    }
                }
            }
        }

        stack_frames.push_back(std::move(af));
        active_protos.push_back(fp);
        auto pop_frame = [&]() {
            if(!fail_reason && !stack_frames.empty()) {
                bail("bail", stack_frames.back().cur_ip, stack_frames.back().proto);
            }
            active_protos.pop_back();
            stack_frames.pop_back();
        };
        auto pop_frame_ok = [&]() {
            active_protos.pop_back();
            stack_frames.pop_back();
        };

        // Helper to emit a branch to bytecode target `tgt_ip`
        auto br_to_ip = [&](IRBlockId from_bb, SQInteger tgt_ip) {
            IRBlockId dst_bb = ip_bb[tgt_ip];
            F.add_edge(from_bb, dst_bb);
            IRVal b = F.emit(from_bb, IR_BR, T_VOID);
            F.insts[b].succ0 = dst_bb;
            F.blocks[from_bb].terminated = true;
        };
        auto condbr_to_ips = [&](IRBlockId from_bb, IRVal cond, SQInteger t_ip, SQInteger f_ip) {
            IRBlockId tbb = ip_bb[t_ip], fbb = ip_bb[f_ip];
            F.add_edge(from_bb, tbb);
            F.add_edge(from_bb, fbb);
            IRVal b = F.emit(from_bb, IR_CONDBR, T_VOID, {cond});
            F.insts[b].succ0 = tbb;
            F.insts[b].succ1 = fbb;
            F.blocks[from_bb].terminated = true;
        };

        IRBlockId cur_bb = ip_bb[0];
        ssa.seal_block(ip_bb[0]);

        for(SQInteger ip = 0; ip < N; ++ip) {
            if(F.insts.size() >= MAX_IR_NODES) { pop_frame(); return false; }
            auto &cur_af = stack_frames.back();
            cur_af.cur_ip = ip;

            if(ip > 0 && ip_bb[ip] >= 0) {
                if(!F.blocks[cur_bb].terminated) {
                    br_to_ip(cur_bb, ip);
                }
                cur_bb = ip_bb[ip];
                if(!is_loop_hdr[ip]) ssa.seal_block(cur_bb);
                if(F.blocks[cur_bb].preds.empty()) {
                    F.blocks[cur_bb].terminated = true;
                    continue;
                }
            }
            if(F.blocks[cur_bb].terminated) continue;
            if(skip_prep[ip]) continue;

            const auto &i = fp->_instructions[ip];
            auto rvar = [&](SQInteger r) -> int32_t { return stack_frames.back().reg_vars[r]; };
            auto rread = [&](SQInteger r) -> IRVal { return ssa.read_var(rvar(r), cur_bb); };
            auto rwrite = [&](SQInteger r, IRVal v) {
                if(r == 255) return;
                ssa.write_var(rvar(r), cur_bb, v);
            };
            auto load_lit = [&](SQInteger lidx) -> IRVal {
                const SQObjectPtr &lit = fp->_literals[lidx];
                switch(sq_type(lit)) {
                case OT_INTEGER: return emit_box(cur_bb, emit_k_int(cur_bb, _integer(lit)), OT_INTEGER);
                case OT_FLOAT:   return emit_box(cur_bb, emit_k_float(cur_bb, _float(lit)), OT_FLOAT);
                case OT_BOOL:    return emit_box(cur_bb, emit_k_bool(cur_bb, _integer(lit) != 0), OT_BOOL);
                case OT_NULL:    return emit_k_null(cur_bb);
                default: {
                    IRVal id = F.emit(cur_bb, IR_K_BOXED_LIT, T_BOXED);
                    F.insts[id].imm_ptr = (uintptr_t)&fp->_literals[lidx];
                    return id;
                }
                }
            };

            switch(i.op) {
            case _OP_LINE:
                break;
            case _OP_LOADINT:
                rwrite(i._arg0, emit_box(cur_bb, emit_k_int(cur_bb, (SQInteger)(SQInt32)i._arg1), OT_INTEGER));
                break;
            case _OP_LOADBOOL:
                rwrite(i._arg0, emit_box(cur_bb, emit_k_bool(cur_bb, i._arg1 != 0), OT_BOOL));
                break;
            case _OP_LOADFLOAT: {
                SQFloat fv = 0;
                std::memcpy(&fv, &i._arg1, sizeof(fv));
                rwrite(i._arg0, emit_box(cur_bb, emit_k_float(cur_bb, fv), OT_FLOAT));
                break;
            }
            case _OP_LOAD:
                rwrite(i._arg0, load_lit(i._arg1));
                break;
            case _OP_DLOAD:
                rwrite(i._arg0, load_lit(i._arg1));
                rwrite(i._arg2, load_lit(i._arg3));
                break;
            case _OP_LOADNULLS: {
                IRVal kn = emit_k_null(cur_bb);
                for(SQInteger n = 0; n < i._arg1; ++n) rwrite(i._arg0 + n, kn);
                break;
            }
            case _OP_MOVE:
                rwrite(i._arg0, rread(i._arg1));
                break;
            case _OP_DMOVE: {
                IRVal v1 = rread(i._arg1);
                IRVal v2 = rread(i._arg3);
                rwrite(i._arg0, v1);
                rwrite(i._arg2, v2);
                break;
            }
            case _OP_GETOUTER: {
                IRVal id = F.emit(cur_bb, IR_LOAD_OUTER, T_BOXED, {stack_frames.back().clo_val});
                F.insts[id].imm_i = i._arg1;
                rwrite(i._arg0, id);
                break;
            }
            case _OP_NEG: {
                int32_t did = snapshot_deopt(cur_bb, ip);
                IRVal sv = rread(i._arg1);
                uint16_t lt = (fb && ip < (SQInteger)fb->sites.size()) ? fb->sites[ip].lhs_types : 0;
                if(lt == SQ_FB_INT || (F.insts[sv].op == IR_BOX && F.insts[sv].imm_i == OT_INTEGER)) {
                    IRVal iv = ensure_int(cur_bb, sv, did);
                    rwrite(i._arg0, emit_box(cur_bb, F.emit(cur_bb, IR_INEG, T_INT, {iv}), OT_INTEGER));
                } else {
                    F.uses_float = true;
                    IRVal fv = -1;
                    if(F.insts[sv].op == IR_BOX && F.insts[sv].imm_i == OT_FLOAT) fv = F.insts[sv].args[0];
                    else {
                        fv = F.emit(cur_bb, IR_GUARD_TAG, T_FLOAT, {sv}, did);
                        F.insts[fv].imm_i = OT_FLOAT;
                    }
                    rwrite(i._arg0, emit_box(cur_bb, F.emit(cur_bb, IR_FNEG, T_FLOAT, {fv}), OT_FLOAT));
                }
                break;
            }
            case _OP_NOT: {
                IRVal bv = ensure_bool(cur_bb, rread(i._arg1));
                rwrite(i._arg0, emit_box(cur_bb, F.emit(cur_bb, IR_NOT, T_BOOL, {bv}), OT_BOOL));
                break;
            }
            case _OP_INCL: case _OP_PINCL: {
                int32_t did = snapshot_deopt(cur_bb, ip);
                IRVal iv = ensure_int(cur_bb, rread(i._arg1), did);
                // The VM reads the increment as a signed byte. Widening the
                // unsigned operand first turns a decrement into an add of 255.
                IRVal nv = F.emit(cur_bb, IR_IADD, T_INT, {iv, emit_k_int(cur_bb, (signed char)i._arg3)});
                IRVal bn = emit_box(cur_bb, nv, OT_INTEGER);
                if(i.op == _OP_PINCL && i._arg0 != 255) rwrite(i._arg0, emit_box(cur_bb, iv, OT_INTEGER));
                rwrite(i._arg1, bn);
                if(i.op == _OP_INCL && i._arg0 != 255) rwrite(i._arg0, bn);
                break;
            }
            case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD: {
                uint16_t lt = (fb && ip < (SQInteger)fb->sites.size()) ? fb->sites[ip].lhs_types : 0;
                uint16_t rt = (fb && ip < (SQInteger)fb->sites.size()) ? fb->sites[ip].rhs_types : 0;
                if(fb && ip < (SQInteger)fb->sites.size() && lt == 0 && rt == 0 && !(F.insts[rread(i._arg2)].op == IR_BOX && F.insts[rread(i._arg1)].op == IR_BOX)) {
                    emit_deopt_term(cur_bb, ip);
                    break;
                }
                // Check operator metamethod on OT_INSTANCE (e.g., Vector._add, Vector._sub, Quaternion._mul)!
                if((lt & SQ_FB_INSTANCE) && fb && ip < (SQInteger)fb->sites.size() && fb->sites[ip].shape_count == 1) {
                    const auto &se = fb->sites[ip].shapes[0];
                    if(sq_type(se.weak_class) == OT_WEAKREF && sq_type(_weakref(se.weak_class)->_obj) == OT_CLASS) {
                        SQClass *cls = _class(_weakref(se.weak_class)->_obj);
                        SQMetaMethod mm_id = (i.op == _OP_ADD) ? MT_ADD : (i.op == _OP_SUB) ? MT_SUB
                                           : (i.op == _OP_MUL) ? MT_MUL : (i.op == _OP_DIV) ? MT_DIV : MT_MODULO;
                        if(cls->_locked && sq_type(cls->_metamethods[mm_id]) == OT_CLOSURE) {
                            SQClosure *mm = _closure(cls->_metamethods[mm_id]);
                            if(!mm->_env && mm->_function->_nparameters == 2 && mm->_function->_ndefaultparams == 0) {
                                F.track_class(cls);
                                F.needs_epoch = true;
                                int32_t did = snapshot_deopt(cur_bb, ip);
                                F.emit(cur_bb, IR_GUARD_EPOCH, T_VOID, {}, did);
                                IRVal lv = rread(i._arg2);
                                IRVal rv = rread(i._arg1);
                                IRVal lptr = ensure_ptr(cur_bb, lv, OT_INSTANCE, did);
                                IRVal gc = F.emit(cur_bb, IR_GUARD_CLASS, T_VOID, {lptr}, did);
                                F.insts[gc].cls = cls;
                                IRVal mm_clo = emit_k_ptr(cur_bb, (uintptr_t)mm);
                                if(can_inline(mm->_function, depth + 1)) {
                                    IRBlockId cont_bb = F.new_block();
                                    int32_t rtmp = ssa.new_var(T_BOXED);
                                    if(!emit_frame(mm->_function, mm, mm_clo, {emit_box(cur_bb, lptr, OT_INSTANCE), rv},
                                                   cur_bb, cont_bb, rtmp, i._arg0, false, depth + 1)) {
                                        pop_frame(); return false;
                                    }
                                    cur_bb = cont_bb;
                                    ssa.seal_block(cur_bb);
                                    rwrite(i._arg0, ssa.read_var(rtmp, cur_bb));
                                    break;
                                } else {
                                    IRVal call_v = F.emit(cur_bb, IR_CALL_DIRECT, T_BOXED, {mm_clo, emit_box(cur_bb, lptr, OT_INSTANCE), rv}, did);
                                    F.insts[call_v].imm_ptr = (uintptr_t)mm->_function;
                                    rwrite(i._arg0, call_v);
                                    break;
                                }
                            }
                        }
                    }
                    pop_frame(); return false;
                }
                int32_t did = snapshot_deopt(cur_bb, ip);
                IRVal lv = rread(i._arg2);
                IRVal rv = rread(i._arg1);
                bool both_int = (lt == SQ_FB_INT && rt == SQ_FB_INT) ||
                                (F.insts[lv].op == IR_BOX && F.insts[lv].imm_i == OT_INTEGER &&
                                 F.insts[rv].op == IR_BOX && F.insts[rv].imm_i == OT_INTEGER);
                if(both_int) {
                    IRVal li = ensure_int(cur_bb, lv, did);
                    IRVal ri = ensure_int(cur_bb, rv, did);
                    if(i.op == _OP_DIV || i.op == _OP_MOD) {
                        IRVal nz = F.emit(cur_bb, IR_ICMP, T_BOOL, {ri, emit_k_int(cur_bb, 0)});
                        F.insts[nz].subop = LLVMIntNE;
                        F.emit(cur_bb, IR_GUARD_TRUE, T_VOID, {nz}, did);
                        // Resume at the bytecode for MIN / -1 (exception) and MIN % -1 (zero).
                        IRVal min_int = emit_k_int(cur_bb, std::numeric_limits<SQInteger>::min());
                        IRVal lhs_is_min = F.emit(cur_bb, IR_ICMP, T_BOOL, {li, min_int});
                        F.insts[lhs_is_min].subop = LLVMIntEQ;
                        IRVal rhs_safe = F.emit(cur_bb, IR_ICMP, T_BOOL, {ri, emit_k_int(cur_bb, -1)});
                        F.insts[rhs_safe].subop = LLVMIntNE;
                        IRVal safe = F.emit(cur_bb, IR_SELECT, T_BOOL, {lhs_is_min, rhs_safe, emit_k_bool(cur_bb, true)});
                        F.emit(cur_bb, IR_GUARD_TRUE, T_VOID, {safe}, did);
                    }
                    IROp iop = (i.op == _OP_ADD) ? IR_IADD : (i.op == _OP_SUB) ? IR_ISUB
                             : (i.op == _OP_MUL) ? IR_IMUL : (i.op == _OP_DIV) ? IR_IDIV : IR_IMOD;
                    rwrite(i._arg0, emit_box(cur_bb, F.emit(cur_bb, iop, T_INT, {li, ri}), OT_INTEGER));
                } else if(i.op != _OP_MOD) {
                    auto fp_pair = ensure_float_pair(cur_bb, lv, rv, lt, rt, did);
                    IROp fop = (i.op == _OP_ADD) ? IR_FADD : (i.op == _OP_SUB) ? IR_FSUB
                             : (i.op == _OP_MUL) ? IR_FMUL : IR_FDIV;
                    rwrite(i._arg0, emit_box(cur_bb, F.emit(cur_bb, fop, T_FLOAT, {fp_pair.first, fp_pair.second}), OT_FLOAT));
                } else {
                    pop_frame(); return false;
                }
                break;
            }
            case _OP_EQ: case _OP_NE: {
                bool is_ne = (i.op == _OP_NE);
                if(typeof_eq[ip].src_reg >= 0) {
                    IRVal sv = rread(typeof_eq[ip].src_reg);
                    if(F.insts[sv].op == IR_BOX) {
                        bool eq = (F.insts[sv].imm_i == (SQInteger)typeof_eq[ip].eot);
                        rwrite(i._arg0, emit_box(cur_bb, emit_k_bool(cur_bb, is_ne ? !eq : eq), OT_BOOL));
                        break;
                    }
                    IRVal id = F.emit(cur_bb, IR_TYPEOF_IS, T_BOOL, {sv});
                    F.insts[id].imm_i = (SQInteger)typeof_eq[ip].eot;
                    F.insts[id].subop = is_ne ? 1 : 0;
                    rwrite(i._arg0, emit_box(cur_bb, id, OT_BOOL));
                    break;
                }
                IRVal lv = rread(i._arg2);
                bool rhs_null = (i._arg3 && sq_type(fp->_literals[i._arg1]) == OT_NULL);
                if(rhs_null) {
                    IRVal id = F.emit(cur_bb, IR_EQ_NULL, T_BOOL, {lv});
                    F.insts[id].subop = is_ne ? 1 : 0;
                    rwrite(i._arg0, emit_box(cur_bb, id, OT_BOOL));
                    break;
                }
                IRVal rv = i._arg3 ? load_lit(i._arg1) : rread(i._arg1);
                if(F.insts[rv].op == IR_K_NULL) {
                    IRVal id = F.emit(cur_bb, IR_EQ_NULL, T_BOOL, {lv});
                    F.insts[id].subop = is_ne ? 1 : 0;
                    rwrite(i._arg0, emit_box(cur_bb, id, OT_BOOL));
                    break;
                }
                int32_t did = snapshot_deopt(cur_bb, ip);
                uint16_t lt = (fb && ip < (SQInteger)fb->sites.size()) ? fb->sites[ip].lhs_types : 0;
                uint16_t rt = (fb && ip < (SQInteger)fb->sites.size()) ? fb->sites[ip].rhs_types : 0;
                bool both_int = (lt == SQ_FB_INT && (rt == SQ_FB_INT || (i._arg3 && sq_type(fp->_literals[i._arg1]) == OT_INTEGER))) ||
                                (F.insts[lv].op == IR_BOX && F.insts[lv].imm_i == OT_INTEGER &&
                                 F.insts[rv].op == IR_BOX && F.insts[rv].imm_i == OT_INTEGER);
                if(both_int) {
                    IRVal c = F.emit(cur_bb, IR_ICMP, T_BOOL, {ensure_int(cur_bb, lv, did), ensure_int(cur_bb, rv, did)});
                    F.insts[c].subop = is_ne ? LLVMIntNE : LLVMIntEQ;
                    rwrite(i._arg0, emit_box(cur_bb, c, OT_BOOL));
                } else {
                    auto fp_pair = ensure_float_pair(cur_bb, lv, rv, lt, rt, did);
                    IRVal c = F.emit(cur_bb, IR_FCMP, T_BOOL, {fp_pair.first, fp_pair.second});
                    F.insts[c].subop = is_ne ? LLVMRealUNE : LLVMRealOEQ;
                    rwrite(i._arg0, emit_box(cur_bb, c, OT_BOOL));
                }
                break;
            }
            case _OP_CMP: case _OP_JCMP: {
                SQInteger cmp_op = i._arg3;
                if(cmp_op == CMP_3W) { pop_frame(); return false; }
                SQInteger lreg = i._arg2;
                SQInteger rreg = (i.op == _OP_CMP) ? i._arg1 : i._arg0;
                IRVal lv = rread(lreg), rv = rread(rreg);
                int32_t did = snapshot_deopt(cur_bb, ip);
                uint16_t lt = (fb && ip < (SQInteger)fb->sites.size()) ? fb->sites[ip].lhs_types : 0;
                uint16_t rt = (fb && ip < (SQInteger)fb->sites.size()) ? fb->sites[ip].rhs_types : 0;
                bool both_int = (lt == SQ_FB_INT && rt == SQ_FB_INT) ||
                                (F.insts[lv].op == IR_BOX && F.insts[lv].imm_i == OT_INTEGER &&
                                 F.insts[rv].op == IR_BOX && F.insts[rv].imm_i == OT_INTEGER);
                IRVal cond;
                if(both_int) {
                    cond = F.emit(cur_bb, IR_ICMP, T_BOOL, {ensure_int(cur_bb, lv, did), ensure_int(cur_bb, rv, did)});
                    F.insts[cond].subop = (cmp_op == CMP_L) ? LLVMIntSLT : (cmp_op == CMP_LE) ? LLVMIntSLE
                                        : (cmp_op == CMP_G) ? LLVMIntSGT : LLVMIntSGE;
                } else {
                    auto fp_pair = ensure_float_pair(cur_bb, lv, rv, lt, rt, did);
                    // Numeric guards convert both values to double. Keep
                    // the original tags for signed zero and NaN ordering.
                    if(cmp_op == CMP_L || cmp_op == CMP_GE) {
                        cond = F.emit(cur_bb, IR_FCMP, T_BOOL, {fp_pair.first, fp_pair.second});
                        F.insts[cond].subop = cmp_op == CMP_L ? LLVMRealOLT : LLVMRealUGE;
                    } else {
                        auto is_float = [&](IRVal value) {
                            IRVal test = F.emit(cur_bb, IR_TYPEOF_IS, T_BOOL, {value});
                            F.insts[test].imm_i = OT_FLOAT;
                            return test;
                        };
                        IRVal both = F.emit(cur_bb, IR_SELECT, T_BOOL,
                                            {is_float(lv), is_float(rv), emit_k_bool(cur_bb, false)});
                        cond = F.emit(cur_bb, IR_FLOAT_ORDER, T_BOOL, {fp_pair.first, fp_pair.second, both});
                        F.insts[cond].subop = cmp_op;
                    }
                }
                if(i.op == _OP_CMP) {
                    rwrite(i._arg0, emit_box(cur_bb, cond, OT_BOOL));
                } else {
                    condbr_to_ips(cur_bb, cond, ip + 1, ip + 1 + i._arg1);
                }
                break;
            }
            case _OP_JMP:
                br_to_ip(cur_bb, ip + 1 + i._arg1);
                break;
            case _OP_JZ: {
                IRVal cond = ensure_bool(cur_bb, rread(i._arg0));
                if(F.insts[cond].op == IR_K_BOOL) {
                    br_to_ip(cur_bb, F.insts[cond].imm_i ? (ip + 1) : (ip + 1 + i._arg1));
                } else {
                    condbr_to_ips(cur_bb, cond, ip + 1, ip + 1 + i._arg1);
                }
                break;
            }
            case _OP_AND: case _OP_OR: {
                IRVal sv = rread(i._arg2);
                IRVal cond = ensure_bool(cur_bb, sv);
                IRVal is_short = (i.op == _OP_AND) ? F.emit(cur_bb, IR_NOT, T_BOOL, {cond}) : cond;
                IRBlockId short_bb = F.new_block();
                IRBlockId fall_bb = ip_bb[ip + 1];
                F.add_edge(cur_bb, short_bb);
                F.add_edge(cur_bb, fall_bb);
                IRVal cb = F.emit(cur_bb, IR_CONDBR, T_VOID, {is_short});
                F.insts[cb].succ0 = short_bb;
                F.insts[cb].succ1 = fall_bb;
                F.blocks[cur_bb].terminated = true;
                ssa.seal_block(short_bb);
                ssa.write_var(rvar(i._arg0), short_bb, sv);
                br_to_ip(short_bb, ip + 1 + i._arg1);
                break;
            }
            case _OP_INSTANCEOF: {
                IRVal lv = rread(i._arg2);
                if(F.insts[lv].op == IR_BOX &&
                   (F.insts[lv].imm_i == OT_INTEGER || F.insts[lv].imm_i == OT_FLOAT ||
                    F.insts[lv].imm_i == OT_BOOL || F.insts[lv].imm_i == OT_NULL)) {
                    rwrite(i._arg0, emit_box(cur_bb, emit_k_bool(cur_bb, false), OT_BOOL));
                    break;
                }
                IRVal rv = rread(i._arg1);
                int32_t did = snapshot_deopt(cur_bb, ip);
                IRVal id = F.emit(cur_bb, IR_INSTANCEOF, T_BOOL, {lv, rv}, did);
                rwrite(i._arg0, emit_box(cur_bb, id, OT_BOOL));
                break;
            }
            case _OP_NEWOBJ: {
                if(i._arg3 == NOT_TABLE) {
                    IRVal tv = F.emit(cur_bb, IR_NEW_TABLE, T_PTR);
                    F.insts[tv].imm_i = i._arg1;
                    rwrite(i._arg0, emit_box(cur_bb, tv, OT_TABLE));
                    break;
                }
                pop_frame(); return false;
            }
            case _OP_NEWSLOT: {
                SQString *key_str = nullptr;
                if(!find_const_string_key(fp, cur_af.analysis, ip, i._arg2, key_str)) {
                    pop_frame(); return false;
                }
                int32_t did = snapshot_deopt(cur_bb, ip);
                IRVal tv = ensure_ptr(cur_bb, rread(i._arg1), OT_TABLE, did);
                IRVal vv = rread(i._arg3);
                IRVal s = F.emit(cur_bb, IR_TABLE_SETK, T_VOID, {tv, vv});
                F.insts[s].key = key_str;
                if(i._arg0 != 255) rwrite(i._arg0, vv);
                break;
            }
            case _OP_GETK: case _OP_GET: {
                SQInteger recv_reg = (i.op == _OP_GETK) ? i._arg2 : i._arg1;
                bool is_k = (i.op == _OP_GETK);
                SQString *key_str = nullptr;
                bool has_str_key = find_const_string_key_ssa(fp, cur_af.analysis, ip, is_k ? -1 : i._arg2,
                                                             is_k ? -1 : rread(i._arg2), key_str);
                IRVal rv = rread(recv_reg);
                // Table GETK on virtual/local NEW_TABLE only (non-virtual tables fall back to general tier for exact release/delegate semantics)
                if(has_str_key && F.insts[rv].op == IR_BOX && F.insts[rv].imm_i == OT_TABLE &&
                   F.insts[F.insts[rv].args[0]].op == IR_NEW_TABLE) {
                    int32_t did = snapshot_deopt(cur_bb, ip);
                    IRVal tp = F.insts[rv].args[0];
                    IRVal gv = F.emit(cur_bb, IR_TABLE_GETK, T_BOXED, {tp}, did);
                    F.insts[gv].key = key_str;
                    rwrite(i._arg0, gv);
                    break;
                }
                // Array indexing!
                if(fb && ip < (SQInteger)fb->sites.size() && fb->sites[ip].lhs_types == SQ_FB_ARRAY && fb->sites[ip].rhs_types == SQ_FB_INT) {
                    int32_t did = snapshot_deopt(cur_bb, ip);
                    IRVal ap = ensure_ptr(cur_bb, rv, OT_ARRAY, did);
                    IRVal idx = is_k ? emit_k_int(cur_bb, _integer(fp->_literals[i._arg1])) : ensure_int(cur_bb, rread(i._arg2), did);
                    rwrite(i._arg0, F.emit(cur_bb, IR_ARR_GET, T_BOXED, {ap, idx}, did));
                    break;
                }
                // Instance member_shapes (monomorphic or polymorphic)
                if(has_str_key && fb && ip < (SQInteger)fb->sites.size() && fb->sites[ip].shape_count > 0 &&
                   fb->sites[ip].shape_count <= SQ_JIT_FB_MAX_POLY) {
                    const auto &sf = fb->sites[ip];
                    std::vector<std::pair<SQClass *, SQInteger>> shapes;
                    bool ok = true;
                    for(uint8_t k = 0; k < sf.shape_count; ++k) {
                        const auto &se = sf.shapes[k];
                        if(se.is_method || sq_type(se.weak_class) != OT_WEAKREF) { ok = false; break; }
                        const SQObject &co = _weakref(se.weak_class)->_obj;
                        if(sq_type(co) != OT_CLASS) { ok = false; break; }
                        SQClass *cls = _class(co);
                        SQObjectPtr midx;
                        if(!cls->_locked || !cls->_members->Get(SQObjectPtr(key_str), midx) || _ismethod(midx)) { ok = false; break; }
                        F.track_class(cls);
                        shapes.push_back({cls, _member_idx(midx)});
                    }
                    if(ok && !shapes.empty()) {
                        F.needs_epoch = true;
                        int32_t did = snapshot_deopt(cur_bb, ip);
                        F.emit(cur_bb, IR_GUARD_EPOCH, T_VOID, {}, did);
                        IRVal inst_p = ensure_ptr(cur_bb, rv, OT_INSTANCE, did);
                        if(shapes.size() == 1) {
                            IRVal gc = F.emit(cur_bb, IR_GUARD_CLASS, T_VOID, {inst_p}, did);
                            F.insts[gc].cls = shapes[0].first;
                            IRVal gf = F.emit(cur_bb, IR_GET_FIELD, T_BOXED, {inst_p});
                            F.insts[gf].cls = shapes[0].first;
                            F.insts[gf].field_idx = shapes[0].second;
                            rwrite(i._arg0, gf);
                        } else {
                            // Polymorphic shape dispatch -> clean IR diamond
                            IRBlockId done_bb = F.new_block();
                            int32_t res_var = ssa.new_var(T_BOXED);
                            IRBlockId chk_bb = cur_bb;
                            for(size_t k = 0; k < shapes.size(); ++k) {
                                IRBlockId hit_bb = F.new_block();
                                IRBlockId miss_bb = F.new_block();
                                IRVal c_ptr = emit_k_ptr(chk_bb, (uintptr_t)shapes[k].first);
                                IRVal is_c = F.emit(chk_bb, IR_INSTANCEOF, T_BOOL, {emit_box(chk_bb, inst_p, OT_INSTANCE), emit_box(chk_bb, c_ptr, OT_CLASS)}, did);
                                F.add_edge(chk_bb, hit_bb);
                                F.add_edge(chk_bb, miss_bb);
                                IRVal cb = F.emit(chk_bb, IR_CONDBR, T_VOID, {is_c});
                                F.insts[cb].succ0 = hit_bb; F.insts[cb].succ1 = miss_bb;
                                F.blocks[chk_bb].terminated = true;
                                ssa.seal_block(hit_bb); ssa.seal_block(miss_bb);
                                IRVal gf = F.emit(hit_bb, IR_GET_FIELD, T_BOXED, {inst_p});
                                F.insts[gf].cls = shapes[k].first; F.insts[gf].field_idx = shapes[k].second;
                                ssa.write_var(res_var, hit_bb, gf);
                                F.add_edge(hit_bb, done_bb);
                                IRVal jb = F.emit(hit_bb, IR_BR, T_VOID); F.insts[jb].succ0 = done_bb;
                                F.blocks[hit_bb].terminated = true;
                                chk_bb = miss_bb;
                            }
                            emit_deopt_term(chk_bb, ip);
                            cur_bb = done_bb;
                            ssa.seal_block(cur_bb);
                            rwrite(i._arg0, ssa.read_var(res_var, cur_bb));
                        }
                        break;
                    }
                }
                // Static class member read (e.g. `Environment.EQUATORIAL_RADIUS`, `Coordinate.EQUATORIAL_RADIUS`)
                if(has_str_key && fb && ip < (SQInteger)fb->sites.size() && fb->sites[ip].lhs_types == SQ_FB_CLASS) {
                    int32_t did = snapshot_deopt(cur_bb, ip);
                    IRVal cp = ensure_ptr(cur_bb, rv, OT_CLASS, did);
                    if(F.insts[cp].op == IR_K_PTR && F.insts[cp].imm_ptr != 0) {
                        SQClass *cls = (SQClass *)(uintptr_t)F.insts[cp].imm_ptr;
                        SQObjectPtr sval;
                        if(cls->_locked && cls->Get(SQObjectPtr(key_str), sval) &&
                           (sq_type(sval) == OT_FLOAT || sq_type(sval) == OT_INTEGER || sq_type(sval) == OT_BOOL)) {
                            F.track_class(cls);
                            F.needs_epoch = true;
                            F.emit(cur_bb, IR_GUARD_EPOCH, T_VOID, {}, did);
                            if(sq_type(sval) == OT_FLOAT) {
                                rwrite(i._arg0, emit_box(cur_bb, emit_k_float(cur_bb, _float(sval)), OT_FLOAT));
                            } else if(sq_type(sval) == OT_INTEGER) {
                                rwrite(i._arg0, emit_box(cur_bb, emit_k_int(cur_bb, _integer(sval)), OT_INTEGER));
                            } else {
                                rwrite(i._arg0, emit_box(cur_bb, emit_k_bool(cur_bb, _integer(sval) != 0), OT_BOOL));
                            }
                            break;
                        }
                    }
                    IRVal gv = F.emit(cur_bb, IR_CLASS_GETK, T_BOXED, {cp}, did);
                    F.insts[gv].key = key_str;
                    rwrite(i._arg0, gv);
                    break;
                }
                // Table member read (e.g. `fm.forces`, `res.moment`)
                if(has_str_key && fb && ip < (SQInteger)fb->sites.size() && fb->sites[ip].lhs_types == SQ_FB_TABLE) {
                    int32_t did = snapshot_deopt(cur_bb, ip);
                    IRVal tp = ensure_ptr(cur_bb, rv, OT_TABLE, did);
                    IRVal gv = F.emit(cur_bb, IR_TABLE_GETK, T_BOXED, {tp}, did);
                    F.insts[gv].key = key_str;
                    rwrite(i._arg0, gv);
                    break;
                }
                // Delegate / roottable lookup via OT_INSTANCE (immutable class/closure/float constants like `Vector`/`Quaternion`/`TAU`/`PI`)
                bool known_ctor_miss = (is_k && has_str_key && i._arg1 == 0 && known_ctor_cls != nullptr &&
                                        known_ctor_inst >= 0 && known_ctor_cls->_locked);
                if(known_ctor_miss) {
                    SQObjectPtr tmp_m;
                    if(known_ctor_cls->_members->Get(SQObjectPtr(key_str), tmp_m)) known_ctor_miss = false;
                }
                if(is_k && has_str_key && sample_clo && sample_clo->_root &&
                   sq_type(sample_clo->_root->_obj) == OT_TABLE &&
                   (known_ctor_miss || (fb && ip < (SQInteger)fb->sites.size() &&
                    (fb->sites[ip].lhs_types & SQ_FB_INSTANCE) && fb->sites[ip].shape_count == 0))) {
                    SQTable *rtbl = _table(sample_clo->_root->_obj);
                    SQObjectPtr rv_root;
                    if(!rtbl->_delegate && rtbl->Get(SQObjectPtr(key_str), rv_root) &&
                       (sq_type(rv_root) == OT_CLASS || sq_type(rv_root) == OT_CLOSURE ||
                        sq_type(rv_root) == OT_NATIVECLOSURE || sq_type(rv_root) == OT_FLOAT)) {
                        rtbl->_jit_epoch_guard = true;
                        F.needs_epoch = true;
                        int32_t did = snapshot_deopt(cur_bb, ip);
                        F.emit(cur_bb, IR_GUARD_EPOCH, T_VOID, {}, did);
                        if(sq_type(rv_root) == OT_FLOAT) {
                            rwrite(i._arg0, emit_box(cur_bb, emit_k_float(cur_bb, _float(rv_root)), OT_FLOAT));
                        } else if(sq_type(rv_root) == OT_CLASS && _class(rv_root)->_locked) {
                            F.track_class(_class(rv_root));
                            rwrite(i._arg0, emit_box(cur_bb, emit_k_ptr(cur_bb, (uintptr_t)_class(rv_root)), OT_CLASS));
                        } else {
                            IRVal gv = F.emit(cur_bb, IR_TABLE_GETK, T_BOXED, {emit_k_ptr(cur_bb, (uintptr_t)rtbl)}, did);
                            F.insts[gv].key = key_str;
                            rwrite(i._arg0, gv);
                        }
                        break;
                    }
                }
                // Skip dead _OP_GETK class load feeding a folded _OP_INSTANCEOF on an unboxed scalar!
                if(is_k && ip + 1 < N && !cur_af.analysis.leaders[ip + 1] &&
                   fp->_instructions[ip + 1].op == _OP_INSTANCEOF &&
                   fp->_instructions[ip + 1]._arg1 == i._arg0) {
                    IRVal ilv = rread(fp->_instructions[ip + 1]._arg2);
                    if(F.insts[ilv].op == IR_BOX &&
                       (F.insts[ilv].imm_i == OT_INTEGER || F.insts[ilv].imm_i == OT_FLOAT ||
                        F.insts[ilv].imm_i == OT_BOOL || F.insts[ilv].imm_i == OT_NULL)) {
                        rwrite(i._arg0, emit_k_null(cur_bb));
                        break;
                    }
                }
                if((!fb && known_ctor_cls != nullptr && recv_reg != 0) ||
                   (fb && ip < (SQInteger)fb->sites.size() && fb->sites[ip].lhs_types == 0)) {
                    emit_deopt_term(cur_bb, ip);
                    break;
                }
                pop_frame(); return false;
            }
            case _OP_SET: {
                if(i._arg1 != 0 && fb && ip < (SQInteger)fb->sites.size() && fb->sites[ip].lhs_types == 0) {
                    emit_deopt_term(cur_bb, ip);
                    break;
                }
                SQString *key_str = nullptr;
                if(!find_const_string_key_ssa(fp, cur_af.analysis, ip, i._arg2, rread(i._arg2), key_str)) {
                    if(fb && ip < (SQInteger)fb->sites.size() && fb->sites[ip].lhs_types == 0) {
                        emit_deopt_term(cur_bb, ip);
                        break;
                    }
                    pop_frame(); return false;
                }
                // Known constructor `this.field = val`
                if(i._arg1 == 0 && known_ctor_cls != nullptr && known_ctor_inst >= 0) {
                    SQObjectPtr midx;
                    if(known_ctor_cls->_members->Get(SQObjectPtr(key_str), midx) && !_ismethod(midx)) {
                        IRVal vv = rread(i._arg3);
                        IRVal sf = F.emit(cur_bb, IR_SET_FIELD, T_VOID, {known_ctor_inst, vv});
                        F.insts[sf].cls = known_ctor_cls;
                        F.insts[sf].field_idx = _member_idx(midx);
                        if(i._arg0 != 255) rwrite(i._arg0, vv);
                        break;
                    }
                }
                if(fb && ip < (SQInteger)fb->sites.size() && fb->sites[ip].shape_count == 1) {
                    const auto &se = fb->sites[ip].shapes[0];
                    if(!se.is_method && sq_type(se.weak_class) == OT_WEAKREF && sq_type(_weakref(se.weak_class)->_obj) == OT_CLASS) {
                        SQClass *cls = _class(_weakref(se.weak_class)->_obj);
                        SQObjectPtr midx;
                        if(cls->_locked && cls->_members->Get(SQObjectPtr(key_str), midx) && !_ismethod(midx)) {
                            F.track_class(cls);
                            F.needs_epoch = true;
                            int32_t did = snapshot_deopt(cur_bb, ip);
                            F.emit(cur_bb, IR_GUARD_EPOCH, T_VOID, {}, did);
                            IRVal inst_p = ensure_ptr(cur_bb, rread(i._arg1), OT_INSTANCE, did);
                            IRVal gc = F.emit(cur_bb, IR_GUARD_CLASS, T_VOID, {inst_p}, did);
                            F.insts[gc].cls = cls;
                            IRVal vv = rread(i._arg3);
                            IRVal sf = F.emit(cur_bb, IR_SET_FIELD, T_VOID, {inst_p, vv});
                            F.insts[sf].cls = cls;
                            F.insts[sf].field_idx = _member_idx(midx);
                            if(i._arg0 != 255) rwrite(i._arg0, vv);
                            break;
                        }
                    }
                }
                if(fb && ip < (SQInteger)fb->sites.size() && fb->sites[ip].lhs_types == 0) {
                    emit_deopt_term(cur_bb, ip);
                    break;
                }
                pop_frame(); return false;
            }
            case _OP_COMPARITH: {
                SQInteger self_reg = (SQInteger)(((SQUnsignedInteger)i._arg1 & 0xFFFF0000u) >> 16);
                SQInteger rhs_reg = (SQInteger)((SQUnsignedInteger)i._arg1 & 0x0000FFFFu);
                SQInteger opch = i._arg3;
                SQString *key_str = nullptr;
                if((opch == '+' || opch == '-' || opch == '*' || opch == '/') &&
                   find_const_string_key(fp, cur_af.analysis, ip, i._arg2, key_str) &&
                   fb && ip < (SQInteger)fb->sites.size() && fb->sites[ip].shape_count == 1) {
                    const auto &se = fb->sites[ip].shapes[0];
                    if(!se.is_method && sq_type(se.weak_class) == OT_WEAKREF && sq_type(_weakref(se.weak_class)->_obj) == OT_CLASS) {
                        SQClass *cls = _class(_weakref(se.weak_class)->_obj);
                        SQObjectPtr midx;
                        if(cls->_locked && cls->_members->Get(SQObjectPtr(key_str), midx) && !_ismethod(midx)) {
                            F.track_class(cls);
                            F.needs_epoch = true;
                            int32_t did = snapshot_deopt(cur_bb, ip);
                            F.emit(cur_bb, IR_GUARD_EPOCH, T_VOID, {}, did);
                            IRVal inst_p = ensure_ptr(cur_bb, rread(self_reg), OT_INSTANCE, did);
                            IRVal gc = F.emit(cur_bb, IR_GUARD_CLASS, T_VOID, {inst_p}, did);
                            F.insts[gc].cls = cls;
                            IRVal cur_v = F.emit(cur_bb, IR_GET_FIELD, T_BOXED, {inst_p});
                            F.insts[cur_v].cls = cls;
                            F.insts[cur_v].field_idx = _member_idx(midx);
                            // Soundness: only use float arithmetic if at least one operand is guaranteed OT_FLOAT!
                            // (Otherwise int /= int must use integer division, not float division!)
                            IRVal rhs_v = rread(rhs_reg);
                            bool rhs_known_float = (F.insts[rhs_v].op == IR_BOX && F.insts[rhs_v].imm_i == OT_FLOAT);
                            F.uses_float = true;
                            IRVal lf = -1;
                            if(rhs_known_float) {
                                lf = ensure_float(cur_bb, cur_v, did);
                            } else {
                                lf = F.emit(cur_bb, IR_GUARD_TAG, T_FLOAT, {cur_v}, did);
                                F.insts[lf].imm_i = OT_FLOAT;
                            }
                            IRVal rf = ensure_float(cur_bb, rhs_v, did);
                            IROp fop = (opch == '+') ? IR_FADD : (opch == '-') ? IR_FSUB : (opch == '*') ? IR_FMUL : IR_FDIV;
                            IRVal res = emit_box(cur_bb, F.emit(cur_bb, fop, T_FLOAT, {lf, rf}), OT_FLOAT);
                            IRVal sf = F.emit(cur_bb, IR_SET_FIELD, T_VOID, {inst_p, res});
                            F.insts[sf].cls = cls;
                            F.insts[sf].field_idx = _member_idx(midx);
                            if(i._arg0 != 255) rwrite(i._arg0, res);
                            break;
                        }
                    }
                }
                if(fb && ip < (SQInteger)fb->sites.size() && fb->sites[ip].lhs_types == 0) {
                    emit_deopt_term(cur_bb, ip);
                    break;
                }
                pop_frame(); return false;
            }
            case _OP_FOREACH: {
                int32_t did = snapshot_deopt(cur_bb, ip);
                IRVal arr_p = ensure_ptr(cur_bb, rread(i._arg0), OT_ARRAY, did);
                IRVal sz = F.emit(cur_bb, IR_ARR_LEN, T_INT, {arr_p});
                IRVal ref_v = rread(i._arg2 + 2);
                IRVal is_null = F.emit(cur_bb, IR_EQ_NULL, T_BOOL, {ref_v});
                F.insts[is_null].subop = 0;
                // Select idx = is_null ? 0 : unbox_int(ref_v)
                IRBlockId null_bb = F.new_block();
                IRBlockId int_bb = F.new_block();
                IRBlockId chk_bb = F.new_block();
                F.add_edge(cur_bb, null_bb); F.add_edge(cur_bb, int_bb);
                IRVal cb1 = F.emit(cur_bb, IR_CONDBR, T_VOID, {is_null});
                F.insts[cb1].succ0 = null_bb; F.insts[cb1].succ1 = int_bb;
                F.blocks[cur_bb].terminated = true;
                ssa.seal_block(null_bb); ssa.seal_block(int_bb);
                int32_t idx_var = ssa.new_var(T_INT);
                ssa.write_var(idx_var, null_bb, emit_k_int(null_bb, 0));
                F.add_edge(null_bb, chk_bb);
                IRVal b1 = F.emit(null_bb, IR_BR, T_VOID); F.insts[b1].succ0 = chk_bb; F.blocks[null_bb].terminated = true;
                ssa.write_var(idx_var, int_bb, ensure_int(int_bb, ref_v, did));
                F.add_edge(int_bb, chk_bb);
                IRVal b2 = F.emit(int_bb, IR_BR, T_VOID); F.insts[b2].succ0 = chk_bb; F.blocks[int_bb].terminated = true;
                ssa.seal_block(chk_bb);
                cur_bb = chk_bb;
                IRVal idx = ssa.read_var(idx_var, cur_bb);
                IRVal has_more = F.emit(cur_bb, IR_ICMP, T_BOOL, {idx, sz});
                F.insts[has_more].subop = LLVMIntULT;
                IRBlockId step_bb = F.new_block();
                IRBlockId exit_bb = ip_bb[ip + 1 + i._arg1];
                F.add_edge(cur_bb, step_bb); F.add_edge(cur_bb, exit_bb);
                IRVal cb2 = F.emit(cur_bb, IR_CONDBR, T_VOID, {has_more});
                F.insts[cb2].succ0 = step_bb; F.insts[cb2].succ1 = exit_bb;
                F.blocks[cur_bb].terminated = true;
                ssa.seal_block(step_bb);
                ssa.write_var(rvar(i._arg2), step_bb, emit_box(step_bb, idx, OT_INTEGER));
                if(i._arg2 + 1 < S) {
                    IRVal elem = F.emit(step_bb, IR_ARR_GET, T_BOXED, {arr_p, idx}, did);
                    ssa.write_var(rvar(i._arg2 + 1), step_bb, elem);
                }
                if(i._arg2 + 2 < S) {
                    IRVal idx1 = F.emit(step_bb, IR_IADD, T_INT, {idx, emit_k_int(step_bb, 1)});
                    ssa.write_var(rvar(i._arg2 + 2), step_bb, emit_box(step_bb, idx1, OT_INTEGER));
                }
                br_to_ip(step_bb, ip + 2);
                break;
            }
            case _OP_POSTFOREACH:
                pop_frame(); return false;
            case _OP_PREPCALLK: {
                if(i._arg1 >= 0 && i._arg1 < fp->_nliterals && sq_type(fp->_literals[i._arg1]) == OT_STRING) {
                    ActiveFrame::LivePrep lp;
                    lp.prep_ip = ip;
                    lp.recv_val = rread(i._arg2);
                    lp.key = _string(fp->_literals[i._arg1]);
                    stack_frames.back().prep_map[i._arg0] = lp;
                    rwrite(i._arg3, lp.recv_val);
                    break;
                }
                pop_frame(); return false;
            }
            case _OP_PREPCALL: {
                SQString *key_str = nullptr;
                if(find_const_string_key(fp, cur_af.analysis, ip, i._arg1, key_str)) {
                    ActiveFrame::LivePrep lp;
                    lp.prep_ip = ip;
                    lp.recv_val = rread(i._arg2);
                    lp.key = key_str;
                    stack_frames.back().prep_map[i._arg0] = lp;
                    rwrite(i._arg3, lp.recv_val);
                    break;
                }
                if(fb) {
                    bool cold = false;
                    for(SQInteger cip = ip + 1; cip < N; ++cip) {
                        if(cur_af.analysis.leaders[cip]) break;
                        const auto &ci = fp->_instructions[cip];
                        if((ci.op == _OP_CALL || ci.op == _OP_TAILCALL) && ci._arg1 == i._arg0) {
                            if(cip < (SQInteger)fb->sites.size() && fb->sites[cip].call_count == 0) cold = true;
                            break;
                        }
                    }
                    if(cold) { emit_deopt_term(cur_bb, ip); break; }
                }
                pop_frame(); return false;
            }
            case _OP_CALL: case _OP_TAILCALL: {
                bool is_tail = (i.op == _OP_TAILCALL);
                ActiveFrame::LivePrep pi;
                auto pmit = stack_frames.back().prep_map.find(i._arg1);
                if(pmit != stack_frames.back().prep_map.end()) {
                    pi = pmit->second;
                    stack_frames.back().prep_map.erase(pmit);
                }
                SQInteger deopt_ip = (pi.prep_ip >= 0) ? pi.prep_ip : ip;
                // Static-type / ctor fast path for `num.tofloat()` / `num.tointeger()` even if callee feedback isn't allocated yet!
                if(pi.prep_ip >= 0 && i._arg3 == 1 && pi.key && pi.recv_val >= 0 &&
                   (known_ctor_cls != nullptr ||
                    (F.insts[pi.recv_val].op == IR_BOX &&
                     (F.insts[pi.recv_val].imm_i == OT_FLOAT || F.insts[pi.recv_val].imm_i == OT_INTEGER))) &&
                   sq_type(F.ss->_number_default_delegate) == OT_TABLE) {
                    const SQChar *ks = _stringval(SQObjectPtr(pi.key));
                    if(scstrcmp(ks, _SC("tofloat")) == 0 || scstrcmp(ks, _SC("tointeger")) == 0) {
                        SQObjectPtr dval;
                        if(_table(F.ss->_number_default_delegate)->Get(SQObjectPtr(pi.key), dval) &&
                           sq_type(dval) == OT_NATIVECLOSURE && !_nativeclosure(dval)->_env) {
                            F.needs_epoch = true;
                            int32_t did = snapshot_deopt(cur_bb, deopt_ip);
                            F.emit(cur_bb, IR_GUARD_EPOCH, T_VOID, {}, did);
                            IRVal builtin_res = -1;
                            if(scstrcmp(ks, _SC("tofloat")) == 0) {
                                IRVal fv = ensure_float(cur_bb, pi.recv_val, did);
                                builtin_res = emit_box(cur_bb, fv, OT_FLOAT);
                            } else if(F.insts[pi.recv_val].imm_i == OT_INTEGER) {
                                builtin_res = pi.recv_val;
                            } else {
                                IRVal fv = ensure_float(cur_bb, pi.recv_val, did);
                                builtin_res = emit_box(cur_bb, F.emit(cur_bb, IR_FTOI, T_INT, {fv}), OT_INTEGER);
                            }
                            if(is_tail) {
                                if(stack_frames.size() == 1) {
                                    F.emit(cur_bb, IR_RET, T_VOID, {builtin_res});
                                    F.blocks[cur_bb].terminated = true;
                                } else {
                                    ssa.write_var(cur_af.ret_var, cur_bb, builtin_res);
                                    F.add_edge(cur_bb, cur_af.ret_bb);
                                    IRVal jb = F.emit(cur_bb, IR_BR, T_VOID); F.insts[jb].succ0 = cur_af.ret_bb;
                                    F.blocks[cur_bb].terminated = true;
                                }
                            } else {
                                rwrite(i._arg0, builtin_res);
                            }
                            break;
                        }
                    }
                }
                if(!fb || ip >= (SQInteger)fb->sites.size()) {
                    if((known_ctor_cls != nullptr && pi.prep_ip >= 0 && pi.key &&
                        scstrcmp(_stringval(SQObjectPtr(pi.key)), _SC("tofloat")) != 0 &&
                        scstrcmp(_stringval(SQObjectPtr(pi.key)), _SC("tointeger")) != 0) ||
                       (pi.prep_ip >= 0 && pi.recv_val >= 0 && F.insts[pi.recv_val].op == IR_K_NULL)) {
                        emit_deopt_term(cur_bb, deopt_ip);
                        break;
                    }
                    pop_frame(); return false;
                }
                const auto &sf = fb->sites[ip];
                if(sf.call_count == 0) {
                    emit_deopt_term(cur_bb, deopt_ip);
                    break;
                }
                // Support monomorphic OR same-target polymorphic calls (e.g. inherited base-class methods across subclasses)!
                std::vector<SQClass *> call_classes;
                if(sf.call_count < 1 || sf.call_count > SQ_JIT_FB_MAX_POLY ||
                   sq_type(sf.calls[0].weak_target) != OT_WEAKREF) {
                    pop_frame(); return false;
                }
                const SQObject &to = _weakref(sf.calls[0].weak_target)->_obj;
                {
                    bool same_target_ok = true;
                    for(uint8_t ck = 0; ck < sf.call_count; ++ck) {
                        if(sq_type(sf.calls[ck].weak_target) != OT_WEAKREF) { same_target_ok = false; break; }
                        const SQObject &tk = _weakref(sf.calls[ck].weak_target)->_obj;
                        if(sq_type(tk) != sq_type(to) || _rawval(tk) != _rawval(to)) { same_target_ok = false; break; }
                        if(sf.call_count > 1) {
                            if(pi.prep_ip < 0 || sq_type(sf.calls[ck].weak_class) != OT_WEAKREF ||
                               sq_type(_weakref(sf.calls[ck].weak_class)->_obj) != OT_CLASS) {
                                same_target_ok = false; break;
                            }
                            SQClass *cc = _class(_weakref(sf.calls[ck].weak_class)->_obj);
                            if(!cc->_locked) { same_target_ok = false; break; }
                            call_classes.push_back(cc);
                        } else if(sq_type(sf.calls[0].weak_class) == OT_WEAKREF &&
                                  sq_type(_weakref(sf.calls[0].weak_class)->_obj) == OT_CLASS) {
                            call_classes.push_back(_class(_weakref(sf.calls[0].weak_class)->_obj));
                        }
                    }
                    if(!same_target_ok) { pop_frame(); return false; }
                }
                auto emit_call_class_guard = [&](IRVal rp, int32_t did) -> bool {
                    if(call_classes.empty()) return false;
                    for(SQClass *cc : call_classes) {
                        if(!cc->_locked) return false;
                        F.track_class(cc);
                    }
                    IRVal gc = F.emit(cur_bb, IR_GUARD_CLASS, T_VOID, {rp}, did);
                    F.insts[gc].cls = call_classes[0];
                    for(size_t ci = 1; ci < call_classes.size(); ++ci) {
                        F.insts[gc].extra_cls.push_back(call_classes[ci]);
                    }
                    return true;
                };

                // Builtin shortcut: assert(cond [, msg]) -> guard cond truthy, else deopt to throw!
                if(pi.prep_ip >= 0 && (i._arg3 == 2 || i._arg3 == 3) && sq_type(to) == OT_NATIVECLOSURE &&
                   scstrcmp(_stringval(SQObjectPtr(pi.key)), _SC("assert")) == 0 &&
                   sample_clo && sample_clo->_root && sq_type(sample_clo->_root->_obj) == OT_TABLE) {
                    SQNativeClosure *nc = _nativeclosure(to);
                    SQObjectPtr aval;
                    if(!nc->_env && _table(sample_clo->_root->_obj)->Get(SQObjectPtr(pi.key), aval) &&
                       sq_type(aval) == OT_NATIVECLOSURE && _nativeclosure(aval) == nc) {
                        F.needs_epoch = true;
                        int32_t did = snapshot_deopt(cur_bb, deopt_ip);
                        F.emit(cur_bb, IR_GUARD_EPOCH, T_VOID, {}, did);
                        if(!call_classes.empty()) {
                            IRVal rp = ensure_ptr(cur_bb, pi.recv_val, OT_INSTANCE, did);
                            if(!emit_call_class_guard(rp, did)) { pop_frame(); return false; }
                        }
                        IRVal cond = ensure_bool(cur_bb, rread(i._arg2 + 1));
                        F.emit(cur_bb, IR_GUARD_TRUE, T_VOID, {cond}, did);
                        IRVal nul = emit_k_null(cur_bb);
                        if(is_tail) {
                            if(stack_frames.size() == 1) {
                                F.emit(cur_bb, IR_RET, T_VOID, {nul});
                                F.blocks[cur_bb].terminated = true;
                            } else {
                                ssa.write_var(cur_af.ret_var, cur_bb, nul);
                                F.add_edge(cur_bb, cur_af.ret_bb);
                                IRVal jb = F.emit(cur_bb, IR_BR, T_VOID); F.insts[jb].succ0 = cur_af.ret_bb;
                                F.blocks[cur_bb].terminated = true;
                            }
                        } else {
                            rwrite(i._arg0, nul);
                        }
                        break;
                    }
                }

                // Builtin shortcuts: tofloat(), tointeger(), len() (ONLY when verified against actual default-delegate native closure!)
                if(pi.prep_ip >= 0 && i._arg3 == 1 && sq_type(to) == OT_NATIVECLOSURE) {
                    SQNativeClosure *nc = _nativeclosure(to);
                    const SQChar *ks = _stringval(SQObjectPtr(pi.key));
                    IRVal builtin_res = -1;
                    if(scstrcmp(ks, _SC("tofloat")) == 0 || scstrcmp(ks, _SC("tointeger")) == 0) {
                        SQObjectPtr dval;
                        if(sq_type(F.ss->_number_default_delegate) == OT_TABLE &&
                           _table(F.ss->_number_default_delegate)->Get(SQObjectPtr(pi.key), dval) &&
                           sq_type(dval) == OT_NATIVECLOSURE && _nativeclosure(dval) == nc && !nc->_env) {
                            F.needs_epoch = true;
                            int32_t did = snapshot_deopt(cur_bb, deopt_ip);
                            F.emit(cur_bb, IR_GUARD_EPOCH, T_VOID, {}, did);
                            if(scstrcmp(ks, _SC("tofloat")) == 0) {
                                IRVal fv = ensure_float(cur_bb, pi.recv_val, did);
                                builtin_res = emit_box(cur_bb, fv, OT_FLOAT);
                            } else {
                                IRVal rv = pi.recv_val;
                                if(F.insts[rv].op == IR_BOX && F.insts[rv].imm_i == OT_INTEGER) {
                                    builtin_res = rv;
                                } else {
                                    IRVal fv = ensure_float(cur_bb, rv, did);
                                    builtin_res = emit_box(cur_bb, F.emit(cur_bb, IR_FTOI, T_INT, {fv}), OT_INTEGER);
                                }
                            }
                        }
                    } else if(scstrcmp(ks, _SC("len")) == 0) {
                        if(nc->IsLengthFor(OT_ARRAY) && !nc->_env &&
                           sq_type(F.ss->_array_len_closure) == OT_NATIVECLOSURE &&
                           _nativeclosure(F.ss->_array_len_closure)->IsLengthFor(OT_ARRAY)) {
                            F.needs_epoch = true;
                            F.needs_default_len = true;
                            F.expected_len_clo = _nativeclosure(F.ss->_array_len_closure);
                            int32_t did = snapshot_deopt(cur_bb, deopt_ip);
                            F.emit(cur_bb, IR_GUARD_EPOCH, T_VOID, {}, did);
                            IRVal ap = ensure_ptr(cur_bb, pi.recv_val, OT_ARRAY, did);
                            builtin_res = emit_box(cur_bb, F.emit(cur_bb, IR_ARR_LEN, T_INT, {ap}), OT_INTEGER);
                        }
                    }
                    if(builtin_res >= 0) {
                        if(is_tail) {
                            if(stack_frames.size() == 1) {
                                F.emit(cur_bb, IR_RET, T_VOID, {builtin_res});
                                F.blocks[cur_bb].terminated = true;
                            } else {
                                ssa.write_var(cur_af.ret_var, cur_bb, builtin_res);
                                F.add_edge(cur_bb, cur_af.ret_bb);
                                IRVal jb = F.emit(cur_bb, IR_BR, T_VOID); F.insts[jb].succ0 = cur_af.ret_bb;
                                F.blocks[cur_bb].terminated = true;
                            }
                        } else {
                            rwrite(i._arg0, builtin_res);
                        }
                        break;
                    }
                }

                // 1. Native math intrinsic!
                if(sq_type(to) == OT_NATIVECLOSURE) {
                    SQNativeClosure *nc = _nativeclosure(to);
                    bool is_extra = false;
                    int mop = ir_match_native_math(nc, i._arg3, is_extra);
                    if(!mop) { pop_frame(); return false; }
                    int32_t did = snapshot_deopt(cur_bb, deopt_ip);
                    if(pi.prep_ip >= 0 && !call_classes.empty()) {
                        F.needs_epoch = true;
                        F.emit(cur_bb, IR_GUARD_EPOCH, T_VOID, {}, did);
                        IRVal rp = ensure_ptr(cur_bb, pi.recv_val, OT_INSTANCE, did);
                        if(!emit_call_class_guard(rp, did)) { pop_frame(); return false; }
                    } else if(pi.prep_ip < 0) {
                        IRVal fp_v = ensure_ptr(cur_bb, rread(i._arg1), OT_NATIVECLOSURE, did);
                        IRVal eq = F.emit(cur_bb, IR_ICMP, T_BOOL, {fp_v, emit_k_ptr(cur_bb, (uintptr_t)nc)});
                        F.insts[eq].subop = LLVMIntEQ;
                        F.emit(cur_bb, IR_GUARD_TRUE, T_VOID, {eq}, did);
                    } else {
                        pop_frame(); return false;
                    }
                    IRVal res_v = -1;
                    if(!is_extra) {
                        IRVal a0 = ensure_float(cur_bb, rread(i._arg2 + 1), did);
                        if(mop == IRM_ATAN2 || mop == IRM_POW || mop == IRM_HYPOT) {
                            IRVal a1 = ensure_float(cur_bb, rread(i._arg2 + 2), did);
                            IRVal mv = F.emit(cur_bb, IR_MATH2, T_FLOAT, {a0, a1});
                            F.insts[mv].subop = mop;
                            res_v = emit_box(cur_bb, mv, OT_FLOAT);
                        } else {
                            IRVal mv = F.emit(cur_bb, IR_MATH1, T_FLOAT, {a0});
                            F.insts[mv].subop = mop;
                            res_v = emit_box(cur_bb, mv, OT_FLOAT);
                        }
                    } else {
                        // 1=abs, 2=min, 3=max, 4=clamp, 5=lerp, 6=deg2rad, 7=rad2deg, 10=isfinite, 11=isnan
                        IRVal r1 = rread(i._arg2 + 1);
                        bool all_int = is_known_int(r1);
                        for(int n = 2; n < i._arg3; ++n)
                            all_int = all_int && is_known_int(rread(i._arg2 + n));
                        if(mop == 1 && all_int) {
                            IRVal iv = ensure_int(cur_bb, r1, did);
                            IRVal lt0 = F.emit(cur_bb, IR_ICMP, T_BOOL, {iv, emit_k_int(cur_bb, 0)});
                            F.insts[lt0].subop = LLVMIntSLT;
                            IRVal neg = F.emit(cur_bb, IR_INEG, T_INT, {iv});
                            res_v = emit_box(cur_bb, F.emit(cur_bb, IR_SELECT, T_INT, {lt0, neg, iv}), OT_INTEGER);
                        } else if((mop == 2 || mop == 3) && all_int) {
                            IRVal i0 = ensure_int(cur_bb, r1, did);
                            IRVal i1 = ensure_int(cur_bb, rread(i._arg2 + 2), did);
                            IRVal cmp = F.emit(cur_bb, IR_ICMP, T_BOOL, {i0, i1});
                            F.insts[cmp].subop = (mop == 2) ? LLVMIntSLT : LLVMIntSGT;
                            res_v = emit_box(cur_bb, F.emit(cur_bb, IR_SELECT, T_INT, {cmp, i0, i1}), OT_INTEGER);
                        } else if(mop == 1) {
                            IRVal mv = F.emit(cur_bb, IR_MATH1, T_FLOAT, {ensure_float(cur_bb, r1, did)});
                            F.insts[mv].subop = IRM_FABS;
                            res_v = emit_box(cur_bb, mv, OT_FLOAT);
                        } else if(mop == 2 || mop == 3) {
                            auto pair = ensure_float_pair(cur_bb, r1, rread(i._arg2 + 2), 0, 0, did);
                            res_v = emit_box(cur_bb, F.emit(cur_bb, mop == 2 ? IR_FMIN : IR_FMAX,
                                             T_FLOAT, {pair.first, pair.second}), OT_FLOAT);
                        } else if(mop == 4) {
                            IRVal lo = rread(i._arg2 + 2), hi = rread(i._arg2 + 3);
                            if(all_int) {
                                auto value = F.emit(cur_bb, IR_ICLAMP, T_INT, {ensure_int(cur_bb, r1, did),
                                    ensure_int(cur_bb, lo, did), ensure_int(cur_bb, hi, did)});
                                res_v = emit_box(cur_bb, value, OT_INTEGER);
                            } else {
                                // Dynamic all-integer calls must retain their tag and
                                // full precision, even after floating-point warmup.
                                if(!is_known_float(r1) && !is_known_float(lo) && !is_known_float(hi)) {
                                    auto any = emit_k_bool(cur_bb, false);
                                    for(auto arg : {r1, lo, hi}) {
                                        if(is_known_int(arg)) continue;
                                        auto test = F.emit(cur_bb, IR_TYPEOF_IS, T_BOOL, {arg});
                                        F.insts[test].imm_i = OT_FLOAT;
                                        any = F.emit(cur_bb, IR_SELECT, T_BOOL, {test, emit_k_bool(cur_bb, true), any});
                                    }
                                    F.emit(cur_bb, IR_GUARD_TRUE, T_VOID, {any}, did);
                                }
                                auto value = F.emit(cur_bb, IR_FCLAMP, T_FLOAT, {ensure_float(cur_bb, r1, did),
                                    ensure_float(cur_bb, lo, did), ensure_float(cur_bb, hi, did)});
                                res_v = emit_box(cur_bb, value, OT_FLOAT);
                            }
                        } else if(mop == 5) {
                            IRVal a0 = ensure_float(cur_bb, r1, did);
                            IRVal a1 = ensure_float(cur_bb, rread(i._arg2 + 2), did);
                            IRVal a2 = ensure_float(cur_bb, rread(i._arg2 + 3), did);
                            res_v = emit_box(cur_bb, F.emit(cur_bb, IR_FLERP, T_FLOAT, {a0, a1, a2}), OT_FLOAT);
                        } else if(mop == 6 || mop == 7) {
                            double k = (mop == 6) ? (3.14159265358979323846 / 180.0) : (180.0 / 3.14159265358979323846);
                            res_v = emit_box(cur_bb, F.emit(cur_bb, IR_FMUL, T_FLOAT, {ensure_float(cur_bb, r1, did), emit_k_float(cur_bb, k)}), OT_FLOAT);
                        } else if(mop == 10 || mop == 11) {
                            IRVal a0 = ensure_float(cur_bb, r1, did);
                            res_v = emit_box(cur_bb, F.emit(cur_bb, mop == 10 ? IR_ISFINITE : IR_ISNAN, T_BOOL, {a0}), OT_BOOL);
                        }
                    }
                    if(is_tail) {
                        if(stack_frames.size() == 1) {
                            F.emit(cur_bb, IR_RET, T_VOID, {res_v});
                            F.blocks[cur_bb].terminated = true;
                        } else {
                            ssa.write_var(cur_af.ret_var, cur_bb, res_v);
                            F.add_edge(cur_bb, cur_af.ret_bb);
                            IRVal jb = F.emit(cur_bb, IR_BR, T_VOID); F.insts[jb].succ0 = cur_af.ret_bb;
                            F.blocks[cur_bb].terminated = true;
                        }
                    } else {
                        rwrite(i._arg0, res_v);
                    }
                    break;
                }

                // 2. Class constructor (CS_CLASS_CONSTRUCT) -> IR_NEW_INST + inline constructor!
                if(sq_type(to) == OT_CLASS) {
                    SQClass *cls = _class(to);
                    SQObjectPtr ctor_obj;
                    if(!cls->_locked || !cls->GetConstructor(ctor_obj) || sq_type(ctor_obj) != OT_CLOSURE) {
                        pop_frame(); return false;
                    }
                    SQClosure *ctor = _closure(ctor_obj);
                    SQFunctionProto *cfp = ctor->_function;
                    SQInteger min_a = cfp->_nparameters - cfp->_ndefaultparams;
                    bool ctor_can_inline = can_inline(cfp, depth + 1) ||
                        (depth + 1 < MAX_INLINE_DEPTH && cfp->_ninstructions <= 80 &&
                         ir_proto_opcodes_ok(cfp) && F.insts.size() + 200 < MAX_IR_NODES &&
                         std::find(active_protos.begin(), active_protos.end(), cfp) == active_protos.end());
                    if(ctor->_env || i._arg3 < min_a || i._arg3 > cfp->_nparameters || !ctor_can_inline) {
                        pop_frame(); return false;
                    }
                    F.track_class(cls);
                    F.needs_epoch = true;
                    int32_t did = snapshot_deopt(cur_bb, deopt_ip);
                    F.emit(cur_bb, IR_GUARD_EPOCH, T_VOID, {}, did);
                    if(pi.prep_ip >= 0 && !call_classes.empty()) {
                        IRVal rp = ensure_ptr(cur_bb, pi.recv_val, OT_INSTANCE, did);
                        if(!emit_call_class_guard(rp, did)) { pop_frame(); return false; }
                    } else if(pi.prep_ip < 0) {
                        IRVal cp = ensure_ptr(cur_bb, rread(i._arg1), OT_CLASS, did);
                        IRVal eq = F.emit(cur_bb, IR_ICMP, T_BOOL, {cp, emit_k_ptr(cur_bb, (uintptr_t)cls)});
                        F.insts[eq].subop = LLVMIntEQ;
                        F.emit(cur_bb, IR_GUARD_TRUE, T_VOID, {eq}, did);
                    } else {
                        pop_frame(); return false;
                    }
                    IRVal inst_v = F.emit(cur_bb, IR_NEW_INST, T_PTR);
                    F.insts[inst_v].cls = cls;
                    F.alloc_cls[inst_v] = cls;

                    std::vector<IRVal> cargs(cfp->_nparameters);
                    cargs[0] = emit_box(cur_bb, inst_v, OT_INSTANCE);
                    for(SQInteger a = 1; a < i._arg3; ++a) cargs[a] = rread(i._arg2 + a);
                    SQInteger fdef = cfp->_nparameters - cfp->_ndefaultparams;
                    for(SQInteger a = i._arg3; a < cfp->_nparameters; ++a) {
                        const SQObjectPtr &def = ctor->_defaultparams[a - fdef];
                        if(sq_type(def) == OT_INTEGER) cargs[a] = emit_box(cur_bb, emit_k_int(cur_bb, _integer(def)), OT_INTEGER);
                        else if(sq_type(def) == OT_FLOAT) cargs[a] = emit_box(cur_bb, emit_k_float(cur_bb, _float(def)), OT_FLOAT);
                        else if(sq_type(def) == OT_BOOL) cargs[a] = emit_box(cur_bb, emit_k_bool(cur_bb, _integer(def) != 0), OT_BOOL);
                        else if(sq_type(def) == OT_NULL) cargs[a] = emit_k_null(cur_bb);
                        else {
                            IRVal lv = F.emit(cur_bb, IR_K_BOXED_LIT, T_BOXED);
                            F.insts[lv].imm_ptr = (uintptr_t)&ctor->_defaultparams[a - fdef];
                            cargs[a] = lv;
                        }
                    }
                    // SQVM publishes the instance before entering the constructor.
                    // Its return value is discarded, so a deopt inside that frame
                    // must already have the instance in the caller's destination.
                    // Read all arguments first in case the destination overlaps.
                    IRVal res_box = cargs[0];
                    rwrite(i._arg0, res_box);
                    IRBlockId cont_bb = F.new_block();
                    int32_t dummy_ret = ssa.new_var(T_BOXED);
                    if(!emit_frame(cfp, ctor, emit_k_ptr(cur_bb, (uintptr_t)ctor), cargs,
                                   cur_bb, cont_bb, dummy_ret, 255, false, depth + 1, cls, inst_v)) {
                        pop_frame(); return false;
                    }
                    cur_bb = cont_bb;
                    ssa.seal_block(cur_bb);
                    if(is_tail) {
                        if(stack_frames.size() == 1) {
                            F.emit(cur_bb, IR_RET, T_VOID, {res_box});
                            F.blocks[cur_bb].terminated = true;
                        } else {
                            ssa.write_var(cur_af.ret_var, cur_bb, res_box);
                            F.add_edge(cur_bb, cur_af.ret_bb);
                            IRVal jb = F.emit(cur_bb, IR_BR, T_VOID); F.insts[jb].succ0 = cur_af.ret_bb;
                            F.blocks[cur_bb].terminated = true;
                        }
                    }
                    break;
                }

                // 3. Method or Closure call!
                if(sq_type(to) == OT_CLOSURE) {
                    SQClosure *tc = _closure(to);
                    SQFunctionProto *tfp = tc->_function;
                    SQInteger min_a = tfp->_nparameters - tfp->_ndefaultparams;
                    if(tc->_env || tfp->_bgenerator || tfp->_varparams || i._arg3 < min_a || i._arg3 > tfp->_nparameters) {
                        pop_frame(); return false;
                    }
                    int32_t did = snapshot_deopt(cur_bb, deopt_ip);
                    IRVal clo_ptr = -1;
                    IRVal recv_box = -1;
                    bool is_method = (pi.prep_ip >= 0 && !call_classes.empty());
                    if(is_method) {
                        F.needs_epoch = true;
                        F.emit(cur_bb, IR_GUARD_EPOCH, T_VOID, {}, did);
                        IRVal rp = ensure_ptr(cur_bb, pi.recv_val, OT_INSTANCE, did);
                        if(!emit_call_class_guard(rp, did)) { pop_frame(); return false; }
                        clo_ptr = emit_k_ptr(cur_bb, (uintptr_t)tc);
                        recv_box = emit_box(cur_bb, rp, OT_INSTANCE);
                    } else if(pi.prep_ip < 0) {
                        F.track_proto(tfp);
                        clo_ptr = ensure_ptr(cur_bb, rread(i._arg1), OT_CLOSURE, did);
                        IRVal gcp = F.emit(cur_bb, IR_GUARD_CLO_PROTO, T_VOID, {clo_ptr}, did);
                        F.insts[gcp].imm_ptr = (uintptr_t)tfp;
                        recv_box = rread(i._arg2);
                    } else {
                        pop_frame(); return false;
                    }

                    std::vector<IRVal> cargs(tfp->_nparameters);
                    cargs[0] = recv_box;
                    for(SQInteger a = 1; a < i._arg3; ++a) cargs[a] = rread(i._arg2 + a);
                    SQInteger fdef = tfp->_nparameters - tfp->_ndefaultparams;
                    for(SQInteger a = i._arg3; a < tfp->_nparameters; ++a) {
                        const SQObjectPtr &def = tc->_defaultparams[a - fdef];
                        if(sq_type(def) == OT_INTEGER) cargs[a] = emit_box(cur_bb, emit_k_int(cur_bb, _integer(def)), OT_INTEGER);
                        else if(sq_type(def) == OT_FLOAT) cargs[a] = emit_box(cur_bb, emit_k_float(cur_bb, _float(def)), OT_FLOAT);
                        else if(sq_type(def) == OT_BOOL) cargs[a] = emit_box(cur_bb, emit_k_bool(cur_bb, _integer(def) != 0), OT_BOOL);
                        else if(sq_type(def) == OT_NULL) cargs[a] = emit_k_null(cur_bb);
                        else {
                            IRVal lv = F.emit(cur_bb, IR_K_BOXED_LIT, T_BOXED);
                            F.insts[lv].imm_ptr = (uintptr_t)&tc->_defaultparams[a - fdef];
                            cargs[a] = lv;
                        }
                    }

                    if(can_inline(tfp, depth + 1)) {
                        IRBlockId cont_bb = is_tail ? cur_af.ret_bb : F.new_block();
                        int32_t rtmp = is_tail ? cur_af.ret_var : ssa.new_var(T_BOXED);
                        if(is_tail && stack_frames.size() == 1) {
                            cont_bb = F.new_block();
                            rtmp = ssa.new_var(T_BOXED);
                        }
                        if(!emit_frame(tfp, tc, clo_ptr, cargs, cur_bb, cont_bb, rtmp,
                                       is_tail ? 255 : (SQInteger)i._arg0, is_tail, depth + 1)) {
                            pop_frame(); return false;
                        }
                        if(is_tail && stack_frames.size() == 1) {
                            cur_bb = cont_bb;
                            ssa.seal_block(cur_bb);
                            F.emit(cur_bb, IR_RET, T_VOID, {ssa.read_var(rtmp, cur_bb)});
                            F.blocks[cur_bb].terminated = true;
                        } else if(is_tail) {
                            F.blocks[cur_bb].terminated = true;
                        } else {
                            cur_bb = cont_bb;
                            ssa.seal_block(cur_bb);
                            rwrite(i._arg0, ssa.read_var(rtmp, cur_bb));
                        }
                    } else {
                        // Out-of-line fast direct call!
                        IRVal call_v = F.emit(cur_bb, IR_CALL_DIRECT, T_BOXED, {clo_ptr}, did);
                        for(IRVal a : cargs) F.insts[call_v].args.push_back(a);
                        F.insts[call_v].imm_ptr = (uintptr_t)tfp;
                        if(is_tail) {
                            if(stack_frames.size() == 1) {
                                F.emit(cur_bb, IR_RET, T_VOID, {call_v});
                                F.blocks[cur_bb].terminated = true;
                            } else {
                                ssa.write_var(cur_af.ret_var, cur_bb, call_v);
                                F.add_edge(cur_bb, cur_af.ret_bb);
                                IRVal jb = F.emit(cur_bb, IR_BR, T_VOID); F.insts[jb].succ0 = cur_af.ret_bb;
                                F.blocks[cur_bb].terminated = true;
                            }
                        } else {
                            rwrite(i._arg0, call_v);
                        }
                    }
                    break;
                }
                pop_frame(); return false;
            }
            case _OP_RETURN: {
                IRVal rv = (i._arg0 == 255) ? emit_k_null(cur_bb) : rread(i._arg1);
                if(stack_frames.size() == 1) {
                    F.emit(cur_bb, IR_RET, T_VOID, {rv});
                    F.blocks[cur_bb].terminated = true;
                } else {
                    ssa.write_var(cur_af.ret_var, cur_bb, rv);
                    F.add_edge(cur_bb, cur_af.ret_bb);
                    IRVal jb = F.emit(cur_bb, IR_BR, T_VOID); F.insts[jb].succ0 = cur_af.ret_bb;
                    F.blocks[cur_bb].terminated = true;
                }
                break;
            }
            default:
                pop_frame(); return false;
            }
        }

        // Seal any loop headers now that all back-edges have been emitted!
        for(SQInteger ip = 0; ip < N; ++ip) {
            if(ip_bb[ip] >= 0 && !F.blocks[ip_bb[ip]].sealed) {
                ssa.seal_block(ip_bb[ip]);
            }
        }
        pop_frame_ok();
        return true;
    }
};

// ---------------- Pass 2: CFG, Dominators, Guard Elimination, Folding & PHI Unboxing ----------------

static void replace_all_uses(IRFunc &F, IRVal old_v, IRVal new_v) {
    if(old_v == new_v) return;
    for(auto &ins : F.insts) {
        if(ins.dead) continue;
        for(IRVal &a : ins.args) if(a == old_v) a = new_v;
    }
    for(auto &di : F.deopts) {
        for(auto &df : di.frames) {
            if(df.clo_val == old_v) df.clo_val = new_v;
            for(auto &rv : df.regs) if(rv.second == old_v) rv.second = new_v;
            for(auto &pp : df.pending_preps) if(pp.recv_val == old_v) pp.recv_val = new_v;
        }
        for(auto &vo : di.virtual_objs) {
            if(vo.alloc_val == old_v) vo.alloc_val = new_v;
            for(IRVal &fv : vo.field_vals) if(fv == old_v) fv = new_v;
            for(auto &te : vo.table_entries) if(te.second == old_v) te.second = new_v;
        }
    }
}

static void compute_rpo_and_dom(IRFunc &F, std::vector<IRBlockId> &rpo) {
    const int NB = (int)F.blocks.size();
    for(auto &blk : F.blocks) {
        blk.reachable = false;
        blk.idom = -1;
        blk.dom_children.clear();
        blk.preds.clear();
        blk.succs.clear();
    }
    // Rebuild succs from block terminators
    for(int b = 0; b < NB; ++b) {
        for(IRVal id : F.blocks[b].insns) {
            const auto &ins = F.insts[id];
            if(ins.dead) continue;
            if(ins.op == IR_BR) {
                F.blocks[b].succs.push_back(ins.succ0);
            } else if(ins.op == IR_CONDBR) {
                F.blocks[b].succs.push_back(ins.succ0);
                if(ins.succ1 != ins.succ0) F.blocks[b].succs.push_back(ins.succ1);
            }
        }
    }
    // DFS postorder -> RPO
    std::vector<uint8_t> vis(NB, 0);
    rpo.clear();
    std::function<void(IRBlockId)> dfs = [&](IRBlockId b) {
        vis[b] = 1;
        F.blocks[b].reachable = true;
        for(IRBlockId s : F.blocks[b].succs) {
            if(!vis[s]) dfs(s);
        }
        rpo.push_back(b);
    };
    if(NB > 0) dfs(0);
    std::reverse(rpo.begin(), rpo.end());

    // Populate preds from reachable blocks only
    std::vector<int> rpo_idx(NB, -1);
    for(int i = 0; i < (int)rpo.size(); ++i) rpo_idx[rpo[i]] = i;
    for(IRBlockId b : rpo) {
        for(IRBlockId s : F.blocks[b].succs) {
            F.blocks[s].preds.push_back(b);
        }
    }

    // Cooper-Harvey-Kennedy dominator tree
    if(rpo.empty()) return;
    F.blocks[0].idom = 0;
    auto intersect = [&](IRBlockId b1, IRBlockId b2) -> IRBlockId {
        while(b1 != b2) {
            while(rpo_idx[b1] > rpo_idx[b2]) b1 = F.blocks[b1].idom;
            while(rpo_idx[b2] > rpo_idx[b1]) b2 = F.blocks[b2].idom;
        }
        return b1;
    };
    bool changed = true;
    while(changed) {
        changed = false;
        for(size_t i = 1; i < rpo.size(); ++i) {
            IRBlockId b = rpo[i];
            IRBlockId new_idom = -1;
            for(IRBlockId p : F.blocks[b].preds) {
                if(F.blocks[p].idom != -1) {
                    new_idom = (new_idom == -1) ? p : intersect(p, new_idom);
                }
            }
            if(new_idom != -1 && F.blocks[b].idom != new_idom) {
                F.blocks[b].idom = new_idom;
                changed = true;
            }
        }
    }
    for(size_t i = 1; i < rpo.size(); ++i) {
        IRBlockId b = rpo[i];
        if(F.blocks[b].idom >= 0) F.blocks[F.blocks[b].idom].dom_children.push_back(b);
    }
}

static void opt_guards_and_fold(IRFunc &F) {
    std::vector<IRBlockId> rpo;
    compute_rpo_and_dom(F, rpo);
    if(rpo.empty()) return;

    // 1. PHI unboxing: if all non-self inputs of a T_BOXED PHI are IR_BOX(x_i, same_ot),
    //    rewrite it to an unboxed PHI + single IR_BOX!
    for(IRBlockId b : rpo) {
        auto insns_copy = F.blocks[b].insns;
        for(IRVal id : insns_copy) {
            IRInst &ins = F.insts[id];
            if(ins.dead || ins.op != IR_PHI || ins.ty != T_BOXED) continue;
            SQInteger common_ot = -1;
            bool ok = !ins.args.empty();
            for(IRVal a : ins.args) {
                if(a == id) continue;
                if(a < 0 || F.insts[a].op != IR_BOX) { ok = false; break; }
                if(common_ot == -1) common_ot = F.insts[a].imm_i;
                else if(common_ot != F.insts[a].imm_i) { ok = false; break; }
            }
            if(!ok || common_ot == -1) continue;
            IRType uty = (common_ot == OT_INTEGER) ? T_INT : (common_ot == OT_FLOAT) ? T_FLOAT
                       : (common_ot == OT_BOOL) ? T_BOOL : T_PTR;
            IRVal uphi = F.emit_phi(b, uty);
            F.insts[uphi].imm_i = common_ot; // Keep the tag for loop-carried pointer ownership.
            F.insts[uphi].phi_preds = F.insts[id].phi_preds;
            for(IRVal a : F.insts[id].args) {
                F.insts[uphi].args.push_back(a == id ? uphi : F.insts[a].args[0]);
            }
            // Insert IR_BOX right after PHIs in block b
            IRVal boxed = (IRVal)F.insts.size();
            IRInst bi;
            bi.id = boxed; bi.op = IR_BOX; bi.ty = T_BOXED; bi.bb = b;
            bi.args.push_back(uphi); bi.imm_i = common_ot;
            F.insts.push_back(std::move(bi));
            auto &bv = F.blocks[b].insns;
            size_t pos = 0;
            while(pos < bv.size() && F.insts[bv[pos]].op == IR_PHI) ++pos;
            bv.insert(bv.begin() + pos, boxed);
            F.insts[id].dead = true;
            replace_all_uses(F, id, boxed);
        }
    }

    // 2. Dominator-tree walk: guard deduplication, constant/type folding, INSTANCEOF folding!
    struct DomState {
        std::unordered_map<IRVal, SQClass *> known_cls;
        std::unordered_map<IRVal, std::pair<SQInteger, IRVal>> known_unbox; // boxed -> (ot, unboxed)
        bool epoch_ok = true; // Entry prologue checks epoch!
    };

    std::function<void(IRBlockId, DomState)> walk = [&](IRBlockId b, DomState st) {
        // Loop headers may have calls on back-edges -> conservatively clear epoch_ok at loop headers
        if(F.blocks[b].preds.size() > 1) st.epoch_ok = false;

        auto &bv = F.blocks[b].insns;
        for(size_t idx = 0; idx < bv.size(); ++idx) {
            IRVal id = bv[idx];
            IRInst &ins = F.insts[id];
            if(ins.dead) continue;

            // Simplify GUARD_TAG(BOX(x, ot)) -> x, GUARD_NUM_F(BOX(x, OT_FLOAT)) -> x
            if(ins.op == IR_GUARD_TAG) {
                IRVal src = ins.args[0];
                if(F.insts[src].op == IR_BOX && F.insts[src].imm_i == ins.imm_i) {
                    ins.dead = true;
                    replace_all_uses(F, id, F.insts[src].args[0]);
                    continue;
                }
                auto it = st.known_unbox.find(src);
                if(it != st.known_unbox.end() && it->second.first == ins.imm_i) {
                    ins.dead = true;
                    replace_all_uses(F, id, it->second.second);
                    continue;
                }
                st.known_unbox[src] = {ins.imm_i, id};
            } else if(ins.op == IR_GUARD_NUM_F) {
                IRVal src = ins.args[0];
                if(F.insts[src].op == IR_BOX && F.insts[src].imm_i == OT_FLOAT) {
                    ins.dead = true;
                    replace_all_uses(F, id, F.insts[src].args[0]);
                    continue;
                }
                if(F.insts[src].op == IR_BOX && F.insts[src].imm_i == OT_INTEGER) {
                    ins.op = IR_ITOF;
                    ins.args[0] = F.insts[src].args[0];
                    ins.deopt_id = -1;
                    continue;
                }
                auto it = st.known_unbox.find(src);
                if(it != st.known_unbox.end() && it->second.first == OT_FLOAT) {
                    ins.dead = true;
                    replace_all_uses(F, id, it->second.second);
                    continue;
                }
                st.known_unbox[src] = {OT_FLOAT, id};
            } else if(ins.op == IR_GUARD_EPOCH) {
                if(st.epoch_ok) {
                    ins.dead = true;
                } else {
                    st.epoch_ok = true;
                }
            } else if(ins.op == IR_NEW_INST) {
                st.known_cls[id] = ins.cls;
            } else if(ins.op == IR_GUARD_CLASS) {
                IRVal p = ins.args[0];
                auto it = st.known_cls.find(p);
                if(ins.extra_cls.empty()) {
                    if(it != st.known_cls.end() && it->second == ins.cls) {
                        ins.dead = true;
                    } else {
                        st.known_cls[p] = ins.cls;
                    }
                } else if(it != st.known_cls.end()) {
                    bool matched = (it->second == ins.cls);
                    for(SQClass *ec : ins.extra_cls) if(it->second == ec) matched = true;
                    if(matched) ins.dead = true;
                }
            } else if(ins.op == IR_INSTANCEOF) {
                IRVal lv = ins.args[0];
                IRVal rv = ins.args[1];
                // Unboxed scalar lhs can NEVER be instanceof any class!
                if(F.insts[lv].op == IR_BOX &&
                   (F.insts[lv].imm_i == OT_INTEGER || F.insts[lv].imm_i == OT_FLOAT ||
                    F.insts[lv].imm_i == OT_BOOL || F.insts[lv].imm_i == OT_NULL)) {
                    ins.op = IR_K_BOOL; ins.args.clear(); ins.imm_i = 0; ins.deopt_id = -1;
                    continue;
                }
                // Check if lhs has a known SQClass* and rhs is a known OT_CLASS constant!
                SQClass *lcls = nullptr;
                IRVal lptr = (F.insts[lv].op == IR_BOX && F.insts[lv].imm_i == OT_INSTANCE) ? F.insts[lv].args[0] : lv;
                auto it = st.known_cls.find(lptr);
                if(it != st.known_cls.end()) lcls = it->second;
                SQClass *rcls = nullptr;
                if(F.insts[rv].op == IR_BOX && F.insts[rv].imm_i == OT_CLASS && F.insts[F.insts[rv].args[0]].op == IR_K_PTR) {
                    rcls = (SQClass *)F.insts[F.insts[rv].args[0]].imm_ptr;
                }
                if(lcls && rcls) {
                    bool match = false;
                    for(SQClass *c = lcls; c != nullptr; c = c->_base) if(c == rcls) { match = true; break; }
                    ins.op = IR_K_BOOL; ins.args.clear(); ins.imm_i = match ? 1 : 0; ins.deopt_id = -1;
                    continue;
                }
            } else if(ins.op == IR_EQ_NULL) {
                IRVal lv = ins.args[0];
                if(F.insts[lv].op == IR_K_NULL) {
                    ins.op = IR_K_BOOL; ins.args.clear(); ins.imm_i = ins.subop ? 0 : 1;
                } else if(F.insts[lv].op == IR_BOX && F.insts[lv].imm_i != OT_NULL) {
                    ins.op = IR_K_BOOL; ins.args.clear(); ins.imm_i = ins.subop ? 1 : 0;
                }
            } else if(ins.op == IR_TYPEOF_IS) {
                IRVal lv = ins.args[0];
                if(F.insts[lv].op == IR_BOX) {
                    bool eq = (F.insts[lv].imm_i == ins.imm_i);
                    ins.op = IR_K_BOOL; ins.args.clear(); ins.imm_i = (ins.subop ? !eq : eq) ? 1 : 0;
                } else if(F.insts[lv].op == IR_K_NULL) {
                    bool eq = (ins.imm_i == OT_NULL);
                    ins.op = IR_K_BOOL; ins.args.clear(); ins.imm_i = (ins.subop ? !eq : eq) ? 1 : 0;
                }
            } else if(ins.op == IR_NOT) {
                if(F.insts[ins.args[0]].op == IR_K_BOOL) {
                    ins.op = IR_K_BOOL; ins.imm_i = F.insts[ins.args[0]].imm_i ? 0 : 1; ins.args.clear();
                }
            } else if(ins.op == IR_CONDBR) {
                if(F.insts[ins.args[0]].op == IR_K_BOOL) {
                    IRBlockId tgt = F.insts[ins.args[0]].imm_i ? ins.succ0 : ins.succ1;
                    ins.op = IR_BR; ins.args.clear(); ins.succ0 = tgt; ins.succ1 = -1;
                }
            } else if(ins.op == IR_CALL_DIRECT) {
                st.epoch_ok = false;
            }
        }
        for(IRBlockId ch : F.blocks[b].dom_children) {
            walk(ch, st);
        }
    };
    walk(0, DomState{});
}

// ---------------- Pass 3: Unified Instance & Short-Lived Table Escape Analysis + SROA ----------------

static void opt_escape_and_sroa(IRFunc &F) {
    std::vector<IRBlockId> rpo;
    compute_rpo_and_dom(F, rpo);
    if(rpo.empty()) return;

    // Collect candidate allocations in RPO order: virtualizable NEW_INST, NEW_TABLE,
    // and forward-join IR_PHI merging candidates of the same class / table!
    std::vector<int> rpo_pos(F.blocks.size(), -1);
    for(int i = 0; i < (int)rpo.size(); ++i) rpo_pos[rpo[i]] = i;

    std::unordered_set<IRVal> candidates;
    std::vector<IRVal> candidates_ordered;
    std::unordered_set<IRVal> escaped;
    std::unordered_map<IRVal, SQClass *> cand_cls;   // non-null => instance of cls; null => table
    std::unordered_map<IRVal, bool> cand_is_phi;
    // Map each boxed wrapper IR_BOX(alloc, ot) back to alloc so uses through IR_BOX are tracked accurately
    std::unordered_map<IRVal, IRVal> box_to_alloc;

    auto resolve_alloc = [&](IRVal v) -> IRVal {
        if(candidates.count(v)) return v;
        auto it = box_to_alloc.find(v);
        return (it != box_to_alloc.end()) ? it->second : -1;
    };

    for(IRBlockId b : rpo) {
        for(IRVal id : F.blocks[b].insns) {
            const IRInst &ins = F.insts[id];
            if(ins.dead) continue;
            if(ins.op == IR_NEW_INST && is_virtualizable_class(ins.cls)) {
                candidates.insert(id);
                candidates_ordered.push_back(id);
                cand_cls[id] = ins.cls;
            } else if(ins.op == IR_NEW_TABLE) {
                candidates.insert(id);
                candidates_ordered.push_back(id);
                cand_cls[id] = nullptr;
            }
        }
    }
    if(candidates.empty()) return;
    for(IRBlockId b : rpo) {
        for(IRVal id : F.blocks[b].insns) {
            const IRInst &ins = F.insts[id];
            if(ins.dead) continue;
            if(ins.op == IR_BOX && candidates.count(ins.args[0])) {
                box_to_alloc[id] = ins.args[0];
            }
        }
    }

    // Optimistic fixed-point discovery of virtual IR_PHI candidates (both forward-join AND loop-carried!).
    std::vector<IRVal> all_phis;
    std::unordered_set<IRVal> phi_alive;
    std::unordered_map<IRVal, SQClass *> phi_cls_map; // valid once phi_has_cls[p] is true (nullptr => table)
    std::unordered_set<IRVal> phi_has_cls;
    for(IRBlockId b : rpo) {
        for(IRVal id : F.blocks[b].insns) {
            const IRInst &ins = F.insts[id];
            if(!ins.dead && ins.op == IR_PHI && !ins.args.empty() && ins.phi_preds.size() == ins.args.size()) {
                all_phis.push_back(id);
                phi_alive.insert(id);
            }
        }
    }
    bool phi_changed = true;
    while(phi_changed) {
        phi_changed = false;
        for(IRVal pid : all_phis) {
            if(!phi_alive.count(pid)) continue;
            const IRInst &ins = F.insts[pid];
            IRBlockId b = ins.bb;
            bool ok = true;
            for(size_t k = 0; k < ins.args.size(); ++k) {
                IRBlockId pb = ins.phi_preds[k];
                if(pb < 0 || rpo_pos[pb] < 0) { ok = false; break; }
                IRVal arg = ins.args[k];
                IRVal a = resolve_alloc(arg);
                bool has_c = false;
                SQClass *ac = nullptr;
                if(a >= 0) {
                    has_c = true;
                    ac = cand_cls[a];
                } else if(phi_alive.count(arg)) {
                    if(phi_has_cls.count(arg)) {
                        has_c = true;
                        ac = phi_cls_map[arg];
                    }
                } else {
                    ok = false; break;
                }
                if(has_c) {
                    // Table PHIs remain forward-join only so key discovery is well-ordered in RPO
                    if(ac == nullptr && rpo_pos[pb] >= rpo_pos[b]) { ok = false; break; }
                    if(!phi_has_cls.count(pid)) {
                        phi_has_cls.insert(pid);
                        phi_cls_map[pid] = ac;
                        phi_changed = true;
                    } else if(phi_cls_map[pid] != ac) {
                        ok = false; break;
                    }
                }
            }
            if(!ok) {
                phi_alive.erase(pid);
                phi_has_cls.erase(pid);
                phi_changed = true;
            }
        }
    }
    for(IRVal pid : all_phis) {
        if(phi_alive.count(pid) && phi_has_cls.count(pid)) {
            candidates.insert(pid);
            candidates_ordered.push_back(pid);
            cand_cls[pid] = phi_cls_map[pid];
            cand_is_phi[pid] = true;
        }
    }
    for(IRBlockId b : rpo) {
        for(IRVal id : F.blocks[b].insns) {
            const IRInst &ins = F.insts[id];
            if(!ins.dead && ins.op == IR_BOX && candidates.count(ins.args[0])) {
                box_to_alloc[id] = ins.args[0];
            }
        }
    }

    // Track single SET_FIELD value-use for in-place field reuse, and virtual-table value deps!
    std::unordered_map<IRVal, std::vector<IRVal>> field_store_uses; // alloc -> list of SET_FIELD insn ids where alloc is value
    std::vector<std::pair<IRVal, IRVal>> escape_deps; // (parent_virtual, child_virtual): if parent escapes, child escapes!

    for(IRBlockId b : rpo) {
        for(IRVal id : F.blocks[b].insns) {
            const IRInst &ins = F.insts[id];
            if(ins.dead) continue;
            if(ins.op == IR_BOX && candidates.count(ins.args[0])) continue;
            for(size_t ai = 0; ai < ins.args.size(); ++ai) {
                IRVal al = resolve_alloc(ins.args[ai]);
                if(al < 0) continue;
                bool is_tbl = (cand_cls[al] == nullptr);
                bool is_phi = cand_is_phi.count(al) > 0;
                if(ins.op == IR_PHI && candidates.count(id)) {
                    escape_deps.push_back({id, al});
                    escape_deps.push_back({al, id});
                    continue;
                }
                if(!is_tbl && ins.op == IR_GET_FIELD && ai == 0) {
                    continue;
                }
                if(!is_tbl && !is_phi && ins.op == IR_SET_FIELD && ai == 0) {
                    // Non-escaping receiver use! For SET_FIELD, value must be scalar (or boxed scalar)
                    IRVal vv = ins.args[1];
                    bool is_scalar = (F.insts[vv].ty == T_INT || F.insts[vv].ty == T_FLOAT || F.insts[vv].ty == T_BOOL ||
                                      F.insts[vv].op == IR_K_NULL ||
                                      (F.insts[vv].op == IR_BOX &&
                                       (F.insts[vv].imm_i == OT_INTEGER || F.insts[vv].imm_i == OT_FLOAT ||
                                        F.insts[vv].imm_i == OT_BOOL || F.insts[vv].imm_i == OT_NULL)));
                    if(!is_scalar) escaped.insert(al);
                    continue;
                }
                if(!is_tbl && ins.op == IR_SET_FIELD && ai == 1) {
                    // Candidate for in-place field reuse!
                    field_store_uses[al].push_back(id);
                    continue;
                }
                if(is_tbl && ins.op == IR_TABLE_GETK && ai == 0) {
                    continue;
                }
                if(is_tbl && !is_phi && ins.op == IR_TABLE_SETK && ai == 0) {
                    continue;
                }
                if(ins.op == IR_GUARD_CLASS || ins.op == IR_GUARD_TAG ||
                   ins.op == IR_IS_TRUTHY || ins.op == IR_EQ_NULL || ins.op == IR_TYPEOF_IS) {
                    continue;
                }
                // Any other use (RET, CALL_DIRECT, ARR_GET, non-folded INSTANCEOF, etc.) escapes!
                escaped.insert(al);
            }
        }
    }

    // Propagate escapes across PHI and virtual-table dependencies!
    bool esc_changed = true;
    while(esc_changed) {
        esc_changed = false;
        for(const auto &dep : escape_deps) {
            if(escaped.count(dep.first) && !escaped.count(dep.second)) {
                escaped.insert(dep.second);
                esc_changed = true;
            }
        }
    }

    // Also check in-place reuse candidates: only eligible if stored ONCE as value into a non-virtual receiver!
    std::unordered_map<IRVal, IRVal> inplace_store_of; // alloc -> SET_FIELD id
    for(auto &kv : field_store_uses) {
        IRVal al = kv.first;
        if(escaped.count(al)) continue;
        if(kv.second.size() == 1) {
            IRVal sf_id = kv.second[0];
            IRVal dst_recv = resolve_alloc(F.insts[sf_id].args[0]);
            if(dst_recv < 0) {
                inplace_store_of[al] = sf_id;
                continue;
            }
        }
        escaped.insert(al);
    }
    // Re-propagate in case an in-place candidate escaped!
    esc_changed = true;
    while(esc_changed) {
        esc_changed = false;
        for(const auto &dep : escape_deps) {
            if(escaped.count(dep.first) && !escaped.count(dep.second)) {
                escaped.insert(dep.second);
                esc_changed = true;
            }
        }
    }

    // Scalar-replace every non-escaping NEW_TABLE, forward-join table PHI, NEW_INST, and instance PHI (including loop-carried PHIs)!
    SSAVars ssa(F);
    for(IRBlockId b : rpo) F.blocks[b].sealed = true;
    std::unordered_map<IRVal, std::vector<int32_t>> inst_fvars;
    std::unordered_map<IRVal, std::unordered_map<SQString *, int32_t>> tbl_kvars;
    std::unordered_map<IRVal, std::vector<SQString *>> tbl_keys;

    // Step 1: Short-lived SQTable SROA first (so VirtualObjDeopt table_entries are populated before instance SROA)
    for(IRVal al : candidates_ordered) {
        if(escaped.count(al) || cand_cls[al] != nullptr) continue;
        bool is_phi = cand_is_phi.count(al) > 0;
        IRBlockId def_bb = F.insts[al].bb;
        std::vector<SQString *> keys;
        std::unordered_map<SQString *, int32_t> kvars;
        if(is_phi) {
            const IRInst &pins = F.insts[al];
            std::vector<IRVal> pargs = pins.args;
            std::vector<IRBlockId> ppreds = pins.phi_preds;
            std::unordered_set<SQString *> kset;
            for(IRVal pa : pargs) {
                IRVal src_al = resolve_alloc(pa);
                for(SQString *k : tbl_keys[src_al]) {
                    if(kset.insert(k).second) keys.push_back(k);
                }
            }
            for(SQString *k : keys) {
                int32_t kv = ssa.new_var(T_BOXED);
                kvars[k] = kv;
                IRVal kphi = F.emit_phi(def_bb, T_BOXED);
                F.insts[kphi].phi_preds = ppreds;
                for(size_t i = 0; i < pargs.size(); ++i) {
                    IRVal src_al = resolve_alloc(pargs[i]);
                    auto &skm = tbl_kvars[src_al];
                    auto it = skm.find(k);
                    IRVal vv = -1;
                    if(it != skm.end()) {
                        vv = ssa.read_var(it->second, ppreds[i]);
                    } else {
                        vv = F.emit(ppreds[i], IR_K_NULL, T_BOXED);
                        auto &pbv = F.blocks[ppreds[i]].insns;
                        if(pbv.size() >= 2) {
                            pbv.pop_back();
                            pbv.insert(pbv.end() - 1, vv);
                        }
                    }
                    F.insts[kphi].args.push_back(vv);
                }
                ssa.write_var(kv, def_bb, kphi);
            }
        } else {
            for(IRBlockId b : rpo) {
                std::vector<IRVal> insns_copy = F.blocks[b].insns;
                for(IRVal id : insns_copy) {
                    if(F.insts[id].dead) continue;
                    IROp op = F.insts[id].op;
                    if((op == IR_TABLE_SETK || op == IR_TABLE_GETK) && resolve_alloc(F.insts[id].args[0]) == al) {
                        SQString *k = F.insts[id].key;
                        if(kvars.find(k) == kvars.end()) {
                            int32_t kv = ssa.new_var(T_BOXED);
                            kvars[k] = kv;
                            keys.push_back(k);
                            IRVal kn = F.emit(def_bb, IR_K_NULL, T_BOXED);
                            auto &bv = F.blocks[def_bb].insns;
                            bv.erase(std::find(bv.begin(), bv.end(), kn));
                            auto it_al = std::find(bv.begin(), bv.end(), al);
                            if(it_al != bv.end()) bv.insert(it_al + 1, kn);
                            ssa.write_var(kv, def_bb, kn);
                        }
                    }
                }
            }
        }
        tbl_keys[al] = keys;
        tbl_kvars[al] = kvars;
        auto deopt_refs_tbl = [&](const DeoptInfo &di, IRVal target_al) -> bool {
            for(const auto &df : di.frames) {
                for(const auto &rv : df.regs) if(resolve_alloc(rv.second) == target_al) return true;
                for(const auto &pp : df.pending_preps) if(resolve_alloc(pp.recv_val) == target_al) return true;
            }
            for(const auto &vo : di.virtual_objs) {
                for(IRVal fv : vo.field_vals) if(resolve_alloc(fv) == target_al) return true;
                for(const auto &te : vo.table_entries) if(resolve_alloc(te.second) == target_al) return true;
            }
            return false;
        };
        std::unordered_set<int32_t> snapshotted_deopts;
        for(IRBlockId b : rpo) {
            std::vector<IRVal> insns_copy = F.blocks[b].insns;
            for(IRVal id : insns_copy) {
                if(F.insts[id].dead) continue;
                int32_t did = F.insts[id].deopt_id;
                if(did >= 0 && !snapshotted_deopts.count(did)) {
                    if(deopt_refs_tbl(F.deopts[did], al)) {
                        snapshotted_deopts.insert(did);
                        VirtualObjDeopt vo;
                        vo.alloc_val = al;
                        vo.is_table = true;
                        for(SQString *k : keys) vo.table_entries.push_back({k, ssa.read_var(kvars[k], b)});
                        F.deopts[did].virtual_objs.push_back(std::move(vo));
                    }
                }
                IROp op = F.insts[id].op;
                if(op == IR_TABLE_SETK && resolve_alloc(F.insts[id].args[0]) == al) {
                    ssa.write_var(kvars[F.insts[id].key], b, F.insts[id].args[1]);
                    F.insts[id].dead = true;
                } else if(op == IR_TABLE_GETK && resolve_alloc(F.insts[id].args[0]) == al) {
                    IRVal vv = ssa.read_var(kvars[F.insts[id].key], b);
                    F.insts[id].dead = true;
                    replace_all_uses(F, id, vv);
                } else if(op == IR_GUARD_TAG && resolve_alloc(F.insts[id].args[0]) == al && F.insts[id].imm_i == OT_TABLE) {
                    F.insts[id].dead = true;
                    replace_all_uses(F, id, al);
                } else if(op == IR_IS_TRUTHY && resolve_alloc(F.insts[id].args[0]) == al) {
                    IRInst &ins = F.insts[id];
                    ins.op = IR_K_BOOL; ins.args.clear(); ins.imm_i = 1; ins.deopt_id = -1;
                } else if(op == IR_EQ_NULL && resolve_alloc(F.insts[id].args[0]) == al) {
                    IRInst &ins = F.insts[id];
                    ins.op = IR_K_BOOL; ins.args.clear(); ins.imm_i = ins.subop ? 1 : 0; ins.deopt_id = -1;
                } else if(op == IR_TYPEOF_IS && resolve_alloc(F.insts[id].args[0]) == al) {
                    IRInst &ins = F.insts[id];
                    bool eq = (ins.imm_i == OT_TABLE);
                    ins.op = IR_K_BOOL; ins.args.clear(); ins.imm_i = (ins.subop ? !eq : eq) ? 1 : 0; ins.deopt_id = -1;
                }
            }
        }
        F.insts[al].dead = true;
        for(auto &bkv : box_to_alloc) if(bkv.second == al) F.insts[bkv.first].dead = true;
    }

    // Step 2: 3-Phase Instance SROA (supports NEW_INST, forward-join PHIs, AND loop-carried PHIs!)
    std::unordered_set<IRVal> live_insts;
    std::vector<IRVal> live_inst_order;
    std::unordered_map<IRVal, std::vector<IRVal>> phi_fphis;
    std::unordered_map<IRVal, std::vector<IRVal>> phi_orig_args;
    std::unordered_map<IRVal, std::vector<IRBlockId>> phi_orig_preds;
    std::unordered_map<IRVal, IRVal> inplace_by_sf; // SET_FIELD id -> alloc
    for(auto &kv : inplace_store_of) {
        if(!escaped.count(kv.first) && cand_cls[kv.first] != nullptr) inplace_by_sf[kv.second] = kv.first;
    }

    // Phase A: Allocate per-field SSA variables + default initializers (NEW_INST) or empty PHI shells (IR_PHI)
    for(IRVal al : candidates_ordered) {
        if(escaped.count(al) || cand_cls[al] == nullptr) continue;
        live_insts.insert(al);
        live_inst_order.push_back(al);
        bool is_phi = cand_is_phi.count(al) > 0;
        IRBlockId def_bb = F.insts[al].bb;
        SQClass *cls = cand_cls[al];
        SQInteger nf = (SQInteger)cls->_defaultvalues.size();
        std::vector<int32_t> fvars(nf);
        if(is_phi) {
            phi_orig_args[al] = F.insts[al].args;
            phi_orig_preds[al] = F.insts[al].phi_preds;
            std::vector<IRVal> fphis(nf);
            for(SQInteger f = 0; f < nf; ++f) {
                fvars[f] = ssa.new_var(T_BOXED);
                IRVal fphi = F.emit_phi(def_bb, T_BOXED);
                F.insts[fphi].phi_preds = phi_orig_preds[al];
                fphis[f] = fphi;
                ssa.write_var(fvars[f], def_bb, fphi);
            }
            phi_fphis[al] = std::move(fphis);
        } else {
            for(SQInteger f = 0; f < nf; ++f) {
                fvars[f] = ssa.new_var(T_BOXED);
                const SQObjectPtr &dv = cls->_defaultvalues[f].val;
                IRVal init_v = -1;
                if(sq_type(dv) == OT_INTEGER) {
                    IRVal k = F.emit(def_bb, IR_K_INT, T_INT); F.insts[k].imm_i = _integer(dv);
                    init_v = F.emit(def_bb, IR_BOX, T_BOXED, {k}); F.insts[init_v].imm_i = OT_INTEGER;
                } else if(sq_type(dv) == OT_FLOAT) {
                    F.uses_float = true;
                    IRVal k = F.emit(def_bb, IR_K_FLOAT, T_FLOAT); F.insts[k].imm_f = _float(dv);
                    init_v = F.emit(def_bb, IR_BOX, T_BOXED, {k}); F.insts[init_v].imm_i = OT_FLOAT;
                } else if(sq_type(dv) == OT_BOOL) {
                    IRVal k = F.emit(def_bb, IR_K_BOOL, T_BOOL); F.insts[k].imm_i = _integer(dv) != 0 ? 1 : 0;
                    init_v = F.emit(def_bb, IR_BOX, T_BOXED, {k}); F.insts[init_v].imm_i = OT_BOOL;
                } else {
                    init_v = F.emit(def_bb, IR_K_NULL, T_BOXED);
                }
                auto &bv = F.blocks[def_bb].insns;
                if(bv.size() >= 2) {
                    auto it_al = std::find(bv.begin(), bv.end(), al);
                    if(it_al != bv.end()) {
                        if(F.insts[init_v].op == IR_BOX) {
                            IRVal k_id = F.insts[init_v].args[0];
                            bv.erase(std::find(bv.begin(), bv.end(), init_v));
                            bv.erase(std::find(bv.begin(), bv.end(), k_id));
                            it_al = std::find(bv.begin(), bv.end(), al);
                            bv.insert(it_al + 1, {k_id, init_v});
                        } else {
                            bv.erase(std::find(bv.begin(), bv.end(), init_v));
                            it_al = std::find(bv.begin(), bv.end(), al);
                            bv.insert(it_al + 1, init_v);
                        }
                    }
                }
                ssa.write_var(fvars[f], def_bb, init_v);
            }
        }
        inst_fvars[al] = std::move(fvars);
    }

    // Phase B: Single RPO walk rewriting GET_FIELD / SET_FIELD / INPLACE_SET_INST and snapshotting VirtualObjDeopt!
    if(!live_insts.empty()) {
        std::unordered_map<int32_t, std::unordered_set<IRVal>> snapshotted_deopt_als;
        for(IRBlockId b : rpo) {
            std::vector<IRVal> insns_copy = F.blocks[b].insns;
            for(IRVal id : insns_copy) {
                if(F.insts[id].dead) continue;
                int32_t did = F.insts[id].deopt_id;
                if(did >= 0) {
                    auto &snapped = snapshotted_deopt_als[did];
                    std::vector<IRVal> to_snap;
                    auto check_ref = [&](IRVal v) {
                        IRVal a = resolve_alloc(v);
                        if(a >= 0 && live_insts.count(a) && snapped.insert(a).second) to_snap.push_back(a);
                    };
                    const DeoptInfo &di_c = F.deopts[did];
                    for(const auto &df : di_c.frames) {
                        for(const auto &rv : df.regs) check_ref(rv.second);
                        for(const auto &pp : df.pending_preps) check_ref(pp.recv_val);
                    }
                    for(const auto &vo : di_c.virtual_objs) {
                        for(IRVal fv : vo.field_vals) check_ref(fv);
                        for(const auto &te : vo.table_entries) check_ref(te.second);
                    }
                    for(IRVal a : to_snap) {
                        SQClass *cls = cand_cls[a];
                        const auto &fvars = inst_fvars[a];
                        VirtualObjDeopt vo;
                        vo.alloc_val = a;
                        vo.is_table = false;
                        vo.cls = cls;
                        for(size_t f = 0; f < fvars.size(); ++f) vo.field_vals.push_back(ssa.read_var(fvars[f], b));
                        F.deopts[did].virtual_objs.push_back(std::move(vo));
                    }
                }
                IROp op = F.insts[id].op;
                if(op == IR_SET_FIELD) {
                    IRVal recv_al = resolve_alloc(F.insts[id].args[0]);
                    if(recv_al >= 0 && live_insts.count(recv_al)) {
                        ssa.write_var(inst_fvars[recv_al][F.insts[id].field_idx], b, F.insts[id].args[1]);
                        F.insts[id].dead = true;
                        continue;
                    }
                    auto ipit = inplace_by_sf.find(id);
                    if(ipit != inplace_by_sf.end()) {
                        IRVal val_al = ipit->second;
                        SQClass *cls = cand_cls[val_al];
                        const auto &fvars = inst_fvars[val_al];
                        IRVal dst_p = F.insts[id].args[0];
                        std::vector<IRVal> new_args;
                        new_args.reserve(fvars.size() + 1);
                        new_args.push_back(dst_p);
                        for(size_t f = 0; f < fvars.size(); ++f) new_args.push_back(ssa.read_var(fvars[f], b));
                        IRInst &ins = F.insts[id];
                        ins.op = IR_INPLACE_SET_INST;
                        ins.args = std::move(new_args);
                        ins.cls = cls;
                        continue;
                    }
                } else if(op == IR_GET_FIELD) {
                    IRVal recv_al = resolve_alloc(F.insts[id].args[0]);
                    if(recv_al >= 0 && live_insts.count(recv_al)) {
                        IRVal fv = ssa.read_var(inst_fvars[recv_al][F.insts[id].field_idx], b);
                        F.insts[id].dead = true;
                        replace_all_uses(F, id, fv);
                    }
                } else if(op == IR_GUARD_CLASS) {
                    IRVal recv_al = resolve_alloc(F.insts[id].args[0]);
                    if(recv_al >= 0 && live_insts.count(recv_al)) F.insts[id].dead = true;
                } else if(op == IR_GUARD_TAG && F.insts[id].imm_i == OT_INSTANCE) {
                    IRVal recv_al = resolve_alloc(F.insts[id].args[0]);
                    if(recv_al >= 0 && live_insts.count(recv_al)) {
                        F.insts[id].dead = true;
                        replace_all_uses(F, id, recv_al);
                    }
                } else if(op == IR_IS_TRUTHY) {
                    IRVal recv_al = resolve_alloc(F.insts[id].args[0]);
                    if(recv_al >= 0 && live_insts.count(recv_al)) {
                        IRInst &ins = F.insts[id];
                        ins.op = IR_K_BOOL; ins.args.clear(); ins.imm_i = 1; ins.deopt_id = -1;
                    }
                } else if(op == IR_EQ_NULL) {
                    IRVal recv_al = resolve_alloc(F.insts[id].args[0]);
                    if(recv_al >= 0 && live_insts.count(recv_al)) {
                        IRInst &ins = F.insts[id];
                        ins.op = IR_K_BOOL; ins.args.clear(); ins.imm_i = ins.subop ? 1 : 0; ins.deopt_id = -1;
                    }
                } else if(op == IR_TYPEOF_IS) {
                    IRVal recv_al = resolve_alloc(F.insts[id].args[0]);
                    if(recv_al >= 0 && live_insts.count(recv_al)) {
                        IRInst &ins = F.insts[id];
                        bool eq = (ins.imm_i == OT_INSTANCE);
                        ins.op = IR_K_BOOL; ins.args.clear(); ins.imm_i = (ins.subop ? !eq : eq) ? 1 : 0; ins.deopt_id = -1;
                    }
                }
            }
        }

        // Phase C: Wire up field-PHI incoming operands (now that all SET_FIELDs across loops are recorded!)
        for(IRVal al : live_inst_order) {
            if(!cand_is_phi.count(al)) continue;
            const auto &pargs = phi_orig_args[al];
            const auto &ppreds = phi_orig_preds[al];
            const auto &fphis = phi_fphis[al];
            for(size_t f = 0; f < fphis.size(); ++f) {
                IRVal fphi = fphis[f];
                for(size_t k = 0; k < pargs.size(); ++k) {
                    IRVal src_al = resolve_alloc(pargs[k]);
                    IRVal fv = ssa.read_var(inst_fvars[src_al][f], ppreds[k]);
                    F.insts[fphi].args.push_back(fv);
                }
            }
        }
        for(IRVal al : live_inst_order) {
            F.insts[al].dead = true;
            for(auto &bkv : box_to_alloc) if(bkv.second == al) F.insts[bkv.first].dead = true;
        }
    }
}

// ---------------- Pass 4: Dead Code Elimination ----------------

static bool ir_has_side_effect(IROp op) {
    switch(op) {
    case IR_GUARD_EPOCH: case IR_GUARD_TRUE: case IR_GUARD_TAG: case IR_GUARD_NUM_F:
    case IR_GUARD_CLASS: case IR_GUARD_CLO_PROTO:
    case IR_SET_FIELD: case IR_INPLACE_SET_INST: case IR_TABLE_SETK:
    case IR_CALL_DIRECT: case IR_BR: case IR_CONDBR: case IR_RET: case IR_DEOPT:
        return true;
    default:
        return false;
    }
}

static void opt_dce(IRFunc &F) {
    std::vector<IRBlockId> rpo;
    compute_rpo_and_dom(F, rpo);
    std::vector<bool> live(F.insts.size(), false);
    std::vector<IRVal> work;
    auto mark = [&](IRVal v) {
        if(v >= 0 && v < (IRVal)F.insts.size() && !F.insts[v].dead && !live[v]) {
            live[v] = true;
            work.push_back(v);
        }
    };
    for(IRBlockId b : rpo) {
        for(IRVal id : F.blocks[b].insns) {
            if(!F.insts[id].dead && ir_has_side_effect(F.insts[id].op)) mark(id);
        }
    }
    while(!work.empty()) {
        IRVal id = work.back(); work.pop_back();
        const IRInst &ins = F.insts[id];
        for(IRVal a : ins.args) mark(a);
        if(ins.deopt_id >= 0) {
            const auto &di = F.deopts[ins.deopt_id];
            for(const auto &df : di.frames) {
                mark(df.clo_val);
                for(const auto &rv : df.regs) {
                    if(rv.second >= 0 && !F.insts[rv.second].dead) mark(rv.second);
                }
                for(const auto &pp : df.pending_preps) {
                    if(pp.recv_val >= 0 && !F.insts[pp.recv_val].dead) mark(pp.recv_val);
                }
            }
            for(const auto &vo : di.virtual_objs) {
                for(IRVal fv : vo.field_vals) mark(fv);
                for(const auto &te : vo.table_entries) mark(te.second);
            }
        }
    }
    for(IRBlockId b : rpo) {
        for(IRVal id : F.blocks[b].insns) {
            if(!live[id]) F.insts[id].dead = true;
        }
    }
}

// ---------------- Pass 5: Compact SSA IR -> LLVM IR Lowering ----------------

static void checked_ir(LLVMErrorRef e) {
    if(e) {
        char *msg = LLVMGetErrorMessage(e);
        std::string s = msg ? msg : "LLVM IR tier error";
        if(msg) LLVMDisposeMessage(msg);
        throw std::runtime_error(s);
    }
}

struct IRToLLVM {
    IRFunc &F;
    LLVMContextRef c;
    LLVMModuleRef mod;
    LLVMBuilderRef b;
    LLVMBuilderRef alloca_b;
    LLVMTypeRef word, i32, i8, i1, real, ptr, void_ty, tag_ty;
    LLVMValueRef fn, vm_p, clo_p, sbase_v, out_p;
    LLVMValueRef svals_alloca, tmp_slot, call_res;
    LLVMBasicBlockRef err_bb, entry_guard_fail_bb;

    std::vector<LLVMBasicBlockRef> llvm_bbs;
    std::vector<LLVMBasicBlockRef> block_exit_bbs;
    std::vector<LLVMValueRef> vals;     // scalar/ptr LLVMValueRef, or tag for T_BOXED
    std::vector<LLVMValueRef> box_vals; // i64 raw val for T_BOXED
    std::vector<LLVMBasicBlockRef> deopt_bbs;
    std::vector<LLVMValueRef> owned_allocas;
    std::unordered_map<IRVal, LLVMValueRef> owned_alloc_slot;
    std::string fail_msg;

    LLVMValueRef integer(SQInteger v) { return LLVMConstInt(word, (unsigned long long)v, true); }
    LLVMValueRef ptr_const(uintptr_t p) { return LLVMConstIntToPtr(LLVMConstInt(word, p, false), ptr); }
    LLVMValueRef byte_gep(LLVMValueRef base, SQInteger off, const char *name) {
        LLVMValueRef idx = integer(off);
        return LLVMBuildGEP2(b, i8, base, &idx, 1, name);
    }
    LLVMValueRef slot_type_ptr(LLVMValueRef sp) { return byte_gep(sp, (SQInteger)offsetof(SQObject, _type), "tp"); }
    LLVMValueRef slot_val_ptr(LLVMValueRef sp)  { return byte_gep(sp, (SQInteger)offsetof(SQObject, _unVal), "vp"); }

    LLVMValueRef helper_call(uintptr_t addr, LLVMTypeRef ret_ty, std::initializer_list<LLVMValueRef> args) {
        std::vector<LLVMTypeRef> pt;
        std::vector<LLVMValueRef> av(args.begin(), args.end());
        for(auto v : av) pt.push_back(LLVMTypeOf(v));
        LLVMTypeRef fty = LLVMFunctionType(ret_ty, pt.data(), (unsigned)pt.size(), false);
        return LLVMBuildCall2(b, fty, ptr_const(addr), av.data(), (unsigned)av.size(), ret_ty == void_ty ? "" : "hc");
    }

    void null_slot_fast(LLVMValueRef sp) {
        auto old_t = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(sp), "ot");
        auto old_v = LLVMBuildLoad2(b, ptr, slot_val_ptr(sp), "ov");
        LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_NULL, false), slot_type_ptr(sp));
        LLVMBuildStore(b, integer(0), slot_val_ptr(sp));
        auto is_rc = LLVMBuildICmp(b, LLVMIntNE, LLVMBuildAnd(b, old_t, LLVMConstInt(tag_ty, SQOBJECT_REF_COUNTED, false), "rc"),
                                   LLVMConstInt(tag_ty, 0, false), "irc");
        auto dec_bb = LLVMAppendBasicBlockInContext(c, fn, "nd");
        auto rel_bb = LLVMAppendBasicBlockInContext(c, fn, "nr");
        auto dn_bb  = LLVMAppendBasicBlockInContext(c, fn, "nn");
        LLVMBuildCondBr(b, is_rc, dec_bb, dn_bb);
        LLVMPositionBuilderAtEnd(b, dec_bb);
        auto rp = byte_gep(old_v, (SQInteger)offsetof(SQRefCounted, _uiRef), "rp");
        auto rv = LLVMBuildSub(b, LLVMBuildLoad2(b, word, rp, "r"), integer(1), "r1");
        LLVMBuildStore(b, rv, rp);
        LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, rv, integer(0), "rz"), rel_bb, dn_bb);
        LLVMPositionBuilderAtEnd(b, rel_bb);
        helper_call((uintptr_t)&ir_release_ref, void_ty, {old_v});
        // A final release can run a hook that grows the VM stack.
        reload_svals();
        LLVMBuildBr(b, dn_bb);
        LLVMPositionBuilderAtEnd(b, dn_bb);
    }

    void store_boxed_to_slot_cold(LLVMValueRef sp, LLVMValueRef tag_v, LLVMValueRef val_i64) {
        LLVMValueRef tag_w = (sizeof(SQObjectType) == 4) ? LLVMBuildZExt(b, tag_v, word, "tw") : tag_v;
        helper_call((uintptr_t)&ir_store_slot, void_ty, {sp, tag_w, val_i64});
    }

    void retain_boxed(LLVMValueRef tag_v, LLVMValueRef val_i64) {
        // AddRef new first (handles self-overwrite safely); skip branch completely for compile-time non-refcounted tags!
        bool skip_addref = (LLVMIsAConstantInt(tag_v) != nullptr &&
                            (LLVMConstIntGetZExtValue(tag_v) & (unsigned long long)SQOBJECT_REF_COUNTED) == 0ULL);
        if(!skip_addref) {
            auto is_nrc = LLVMBuildICmp(b, LLVMIntNE, LLVMBuildAnd(b, tag_v, LLVMConstInt(tag_ty, SQOBJECT_REF_COUNTED, false), "nrc"),
                                        LLVMConstInt(tag_ty, 0, false), "inrc");
            auto inc_bb = LLVMAppendBasicBlockInContext(c, fn, "si");
            auto cpy_bb = LLVMAppendBasicBlockInContext(c, fn, "sc");
            LLVMBuildCondBr(b, is_nrc, inc_bb, cpy_bb);
            LLVMPositionBuilderAtEnd(b, inc_bb);
            auto np = LLVMBuildIntToPtr(b, val_i64, ptr, "np");
            auto nrp = byte_gep(np, (SQInteger)offsetof(SQRefCounted, _uiRef), "nrp");
            LLVMBuildStore(b, LLVMBuildAdd(b, LLVMBuildLoad2(b, word, nrp, "nr"), integer(1), "nr1"), nrp);
            LLVMBuildBr(b, cpy_bb);
            LLVMPositionBuilderAtEnd(b, cpy_bb);
        }
    }

    void store_retained(LLVMValueRef sp, LLVMValueRef tag_v, LLVMValueRef val_i64) {
        null_slot_fast(sp);
        LLVMBuildStore(b, tag_v, slot_type_ptr(sp));
        LLVMBuildStore(b, val_i64, slot_val_ptr(sp));
    }

    void store_boxed_to_slot(LLVMValueRef sp, LLVMValueRef tag_v, LLVMValueRef val_i64) {
        retain_boxed(tag_v, val_i64);
        store_retained(sp, tag_v, val_i64);
    }

    // Extract (tag_v, val_i64) for any IRVal (including virtual objects materialized in `vmap`)!
    std::pair<LLVMValueRef, LLVMValueRef> get_boxed_pair(IRVal v, const std::unordered_map<IRVal, LLVMValueRef> *vmap = nullptr) {
        if(v < 0) return {LLVMConstInt(tag_ty, OT_NULL, false), integer(0)};
        if(vmap) {
            auto it = vmap->find(v);
            if(it != vmap->end()) {
                SQObjectType ot = (F.insts[v].op == IR_NEW_TABLE) ? OT_TABLE : OT_INSTANCE;
                return {LLVMConstInt(tag_ty, ot, false), LLVMBuildPtrToInt(b, it->second, word, "vp2i")};
            }
            if(F.insts[v].op == IR_BOX) {
                auto it2 = vmap->find(F.insts[v].args[0]);
                if(it2 != vmap->end()) {
                    return {LLVMConstInt(tag_ty, F.insts[v].imm_i, false), LLVMBuildPtrToInt(b, it2->second, word, "vp2i")};
                }
            }
        }
        const IRInst &ins = F.insts[v];
        if(ins.ty == T_BOXED) {
            if(!vals[v] || !box_vals[v]) return {LLVMConstInt(tag_ty, OT_NULL, false), integer(0)};
            return {vals[v], box_vals[v]};
        }
        if(!vals[v]) return {LLVMConstInt(tag_ty, OT_NULL, false), integer(0)};
        if(ins.ty == T_INT)   return {LLVMConstInt(tag_ty, OT_INTEGER, false), vals[v]};
        if(ins.ty == T_FLOAT) return {LLVMConstInt(tag_ty, OT_FLOAT, false), LLVMBuildBitCast(b, vals[v], word, "f2i")};
        if(ins.ty == T_BOOL)  return {LLVMConstInt(tag_ty, OT_BOOL, false), LLVMBuildZExt(b, vals[v], word, "b2i")};
        if(ins.ty == T_PTR) {
            SQObjectType ot = ins.op == IR_PHI ? (SQObjectType)ins.imm_i :
                              ins.op == IR_NEW_TABLE ? OT_TABLE : OT_INSTANCE;
            return {LLVMConstInt(tag_ty, ot, false), LLVMBuildPtrToInt(b, vals[v], word, "p2i")};
        }
        return {LLVMConstInt(tag_ty, OT_NULL, false), integer(0)};
    }

    void emit_guard(LLVMValueRef cond, int32_t deopt_id) {
        auto ok_bb = LLVMAppendBasicBlockInContext(c, fn, "gok");
        LLVMBuildCondBr(b, cond, ok_bb, deopt_bbs[deopt_id]);
        LLVMPositionBuilderAtEnd(b, ok_bb);
    }

    LLVMValueRef load_svals() {
        return LLVMBuildLoad2(b, ptr, svals_alloca, "sv");
    }
    void reload_svals() {
        auto pp = byte_gep(vm_p, (SQInteger)offsetof(SQVM, _stack) + SQObjectPtrVec::RawValuesOffset(), "svpp");
        LLVMBuildStore(b, LLVMBuildLoad2(b, ptr, pp, "sv"), svals_alloca);
    }
    LLVMValueRef stack_slot_ptr(LLVMValueRef abs_idx) {
        auto off = LLVMBuildMul(b, abs_idx, integer((SQInteger)sizeof(SQObjectPtr)), "soff");
        return LLVMBuildGEP2(b, i8, load_svals(), &off, 1, "sp");
    }

    bool lower(const std::vector<IRBlockId> &rpo) {
        const size_t NB = F.blocks.size();
        const size_t NI = F.insts.size();
        llvm_bbs.assign(NB, nullptr);
        block_exit_bbs.assign(NB, nullptr);
        vals.assign(NI, nullptr);
        box_vals.assign(NI, nullptr);
        deopt_bbs.resize(F.deopts.size());

        std::vector<bool> deopt_used(F.deopts.size(), false);
        for(IRBlockId bb : rpo) {
            for(IRVal id : F.blocks[bb].insns) {
                const IRInst &ins = F.insts[id];
                if(!ins.dead && ins.deopt_id >= 0 && ins.deopt_id < (int32_t)F.deopts.size()) {
                    deopt_used[ins.deopt_id] = true;
                }
            }
        }
        // Track which IR values are referenced in live deopts (needed to know if IR_GET_FIELD can skip OT_WEAKREF check).
        std::vector<bool> used_in_deopt(NI, false);
        for(size_t d = 0; d < F.deopts.size(); ++d) {
            if(!deopt_used[d]) continue;
            const auto &di = F.deopts[d];
            for(const auto &df : di.frames) {
                if(df.clo_val >= 0 && df.clo_val < (IRVal)NI) used_in_deopt[df.clo_val] = true;
                for(const auto &rv : df.regs) if(rv.second >= 0 && rv.second < (IRVal)NI) used_in_deopt[rv.second] = true;
                for(const auto &pp : df.pending_preps) if(pp.recv_val >= 0 && pp.recv_val < (IRVal)NI) used_in_deopt[pp.recv_val] = true;
            }
            for(const auto &vo : di.virtual_objs) {
                for(IRVal fv : vo.field_vals) if(fv >= 0 && fv < (IRVal)NI) used_in_deopt[fv] = true;
                for(const auto &te : vo.table_entries) if(te.second >= 0 && te.second < (IRVal)NI) used_in_deopt[te.second] = true;
            }
        }
        // Only retain IR_GET_FIELD / IR_ARR_GET / IR_TABLE_GETK in an owned alloca if:
        //  1) it is NOT solely consumed by scalar unbox guards, AND
        //  2) a mutation/call can execute between its definition and a use (e.g. `swap_with`).
        std::vector<bool> only_scalar_use(NI, true);
        std::vector<int> def_mut(NI, 0);
        std::vector<int> max_use_mut(NI, 0);
        int mut_seq = 0;
        for(IRBlockId bb : rpo) {
            bool is_join = (F.blocks[bb].preds.size() > 1);
            if(is_join) ++mut_seq; // conservatively bump across loop headers / joins
            for(IRVal id : F.blocks[bb].insns) {
                const IRInst &ins = F.insts[id];
                if(ins.dead) continue;
                def_mut[id] = mut_seq;
                bool is_scalar_guard = (ins.op == IR_GUARD_NUM_F ||
                    (ins.op == IR_GUARD_TAG && (ins.imm_i == OT_INTEGER || ins.imm_i == OT_FLOAT || ins.imm_i == OT_BOOL)));
                for(IRVal a : ins.args) {
                    if(a >= 0 && a < (IRVal)NI) {
                        if(!is_scalar_guard) only_scalar_use[a] = false;
                        if(mut_seq > max_use_mut[a]) max_use_mut[a] = mut_seq;
                    }
                }
                if(ins.op == IR_SET_FIELD || ins.op == IR_INPLACE_SET_INST ||
                   ins.op == IR_TABLE_SETK || ins.op == IR_CALL_DIRECT) {
                    ++mut_seq;
                }
            }
        }
        // Also check PHI back-edges (a value defined before a loop and used in a loop PHI)
        for(IRBlockId bb : rpo) {
            for(IRVal id : F.blocks[bb].insns) {
                const IRInst &ins = F.insts[id];
                if(ins.dead || ins.op != IR_PHI) continue;
                for(IRVal a : ins.args) {
                    if(a >= 0 && a < (IRVal)NI) max_use_mut[a] = mut_seq + 1;
                }
            }
        }
        for(IRBlockId bb : rpo) {
            // In reverse postorder, an unvisited reachable predecessor is a back edge.
            bool loop_header = false;
            for(IRBlockId pred : F.blocks[bb].preds)
                if(F.blocks[pred].reachable && !llvm_bbs[pred]) loop_header = true;
            llvm_bbs[bb] = LLVMAppendBasicBlockInContext(c, fn, ("b" + std::to_string(bb)).c_str());
            for(IRVal id : F.blocks[bb].insns) {
                const IRInst &ins = F.insts[id];
                if(ins.dead) continue;
                bool needs_own = (ins.op == IR_NEW_INST || ins.op == IR_NEW_TABLE) ||
                    (loop_header && ins.op == IR_PHI && (ins.ty == T_BOXED || ins.ty == T_PTR)) ||
                    (ins.op == IR_CALL_DIRECT && !only_scalar_use[id] && (max_use_mut[id] > def_mut[id] || used_in_deopt[id])) ||
                    ((ins.op == IR_GET_FIELD || ins.op == IR_ARR_GET || ins.op == IR_TABLE_GETK || ins.op == IR_CLASS_GETK) &&
                     !only_scalar_use[id] && max_use_mut[id] > def_mut[id]);
                if(needs_own) {
                    auto slot = LLVMBuildAlloca(alloca_b, LLVMArrayType2(i8, sizeof(SQObjectPtr)), "oalc");
                    LLVMSetAlignment(slot, alignof(SQObjectPtr));
                    owned_allocas.push_back(slot);
                    owned_alloc_slot[id] = slot;
                }
            }
        }
        std::vector<bool> deopt_emit(F.deopts.size(), false);
        auto deopt_eq = [](const DeoptInfo &a, const DeoptInfo &b) -> bool {
            if(a.frames.size() != b.frames.size() || a.virtual_objs.size() != b.virtual_objs.size()) return false;
            for(size_t i = 0; i < a.frames.size(); ++i) {
                const auto &fa = a.frames[i], &fb = b.frames[i];
                if(fa.proto != fb.proto || fa.clo_val != fb.clo_val || fa.ip != fb.ip ||
                   fa.call_dst != fb.call_dst || fa.is_tailcall != fb.is_tailcall ||
                   fa.regs != fb.regs || fa.pending_preps.size() != fb.pending_preps.size()) return false;
                for(size_t j = 0; j < fa.pending_preps.size(); ++j) {
                    if(fa.pending_preps[j].fn_reg != fb.pending_preps[j].fn_reg ||
                       fa.pending_preps[j].recv_val != fb.pending_preps[j].recv_val ||
                       fa.pending_preps[j].key != fb.pending_preps[j].key) return false;
                }
            }
            for(size_t i = 0; i < a.virtual_objs.size(); ++i) {
                const auto &va = a.virtual_objs[i], &vb = b.virtual_objs[i];
                if(va.alloc_val != vb.alloc_val || va.is_table != vb.is_table || va.cls != vb.cls ||
                   va.field_vals != vb.field_vals || va.table_entries != vb.table_entries) return false;
            }
            return true;
        };
        std::unordered_map<uint64_t, std::vector<size_t>> deopt_buckets;
        for(size_t d = 0; d < F.deopts.size(); ++d) {
            if(!deopt_used[d]) continue;
            const auto &di = F.deopts[d];
            uint64_t h = (uint64_t)di.frames.size() * 1315423911ULL ^ ((uint64_t)di.virtual_objs.size() << 32);
            for(const auto &fr : di.frames) {
                h = h * 1099511628211ULL ^ (uint64_t)(uintptr_t)fr.proto ^ ((uint64_t)fr.ip << 17) ^ (uint64_t)fr.regs.size();
            }
            size_t dup = d;
            auto &bucket = deopt_buckets[h];
            for(size_t prev : bucket) {
                if(deopt_eq(F.deopts[prev], di)) { dup = prev; break; }
            }
            if(dup != d) {
                deopt_bbs[d] = deopt_bbs[dup];
            } else {
                deopt_bbs[d] = LLVMAppendBasicBlockInContext(c, fn, ("deopt_" + std::to_string(d)).c_str());
                deopt_emit[d] = true;
                bucket.push_back(d);
            }
        }

        // Pre-create LLVM PHI nodes in all reachable blocks
        for(IRBlockId bb : rpo) {
            LLVMPositionBuilderAtEnd(b, llvm_bbs[bb]);
            for(IRVal id : F.blocks[bb].insns) {
                const IRInst &ins = F.insts[id];
                if(ins.dead || ins.op != IR_PHI) continue;
                if(ins.ty == T_BOXED) {
                    vals[id] = LLVMBuildPhi(b, tag_ty, "pt");
                    box_vals[id] = LLVMBuildPhi(b, word, "pv");
                } else {
                    if(ins.ty == T_PTR && !ISREFCOUNTED(ins.imm_i)) {
                        fail_msg = "missing reference tag on pointer phi";
                        return false;
                    }
                    LLVMTypeRef lt = (ins.ty == T_INT) ? word : (ins.ty == T_FLOAT) ? real
                                   : (ins.ty == T_BOOL) ? i1 : ptr;
                    vals[id] = LLVMBuildPhi(b, lt, "p");
                }
            }
        }

        // Emit instructions in RPO!
        struct Incoming { LLVMValueRef slot, tag, bits; };
        std::vector<Incoming> incoming;
        for(IRBlockId bb : rpo) {
            LLVMPositionBuilderAtEnd(b, llvm_bbs[bb]);
            // A producer's slot is overwritten when that instruction runs again.
            // Keep the previous iteration's value live for the body and side exits.
            // PHIs assign in parallel, so retain all inputs before releasing any
            // old owners (including when two loop variables trade places).
            incoming.clear();
            for(IRVal id : F.blocks[bb].insns) {
                if(F.insts[id].op != IR_PHI) break;
                auto slot = owned_alloc_slot.find(id);
                if(slot != owned_alloc_slot.end()) {
                    auto bp = get_boxed_pair(id);
                    retain_boxed(bp.first, bp.second);
                    incoming.push_back({slot->second, bp.first, bp.second});
                }
            }
            for(const auto &value : incoming)
                store_retained(value.slot, value.tag, value.bits);
            for(IRVal id : F.blocks[bb].insns) {
                const IRInst &ins = F.insts[id];
                if(ins.dead || ins.op == IR_PHI) continue;
                for(IRVal a : ins.args) {
                    if(a >= 0 && F.insts[a].ty != T_VOID && !vals[a]) {
                        fail_msg = "missing arg v" + std::to_string(a) + " (op=" + std::to_string((int)F.insts[a].op) +
                                   ", bb=" + std::to_string(F.insts[a].bb) + ", dead=" + std::to_string(F.insts[a].dead ? 1 : 0) +
                                   ") for ins v" + std::to_string(id) + " (op=" + std::to_string((int)ins.op) + ", bb=" + std::to_string(bb) + ")";
                        return false;
                    }
                }
                switch(ins.op) {
                case IR_K_INT:
                    vals[id] = integer(ins.imm_i);
                    break;
                case IR_K_FLOAT:
                    vals[id] = LLVMConstReal(real, (double)ins.imm_f);
                    break;
                case IR_K_BOOL:
                    vals[id] = LLVMConstInt(i1, ins.imm_i ? 1 : 0, false);
                    break;
                case IR_K_NULL:
                    vals[id] = LLVMConstInt(tag_ty, OT_NULL, false);
                    box_vals[id] = integer(0);
                    break;
                case IR_K_PTR:
                    vals[id] = (ins.imm_ptr == 0) ? clo_p : ptr_const(ins.imm_ptr);
                    break;
                case IR_K_BOXED_LIT: {
                    auto lp = ptr_const(ins.imm_ptr);
                    vals[id] = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(lp), "lt");
                    box_vals[id] = LLVMBuildLoad2(b, word, slot_val_ptr(lp), "lv");
                    break;
                }
                case IR_PARAM: {
                    auto sp = stack_slot_ptr(LLVMBuildAdd(b, sbase_v, integer(ins.imm_i), "pi"));
                    vals[id] = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(sp), "pt");
                    box_vals[id] = LLVMBuildLoad2(b, word, slot_val_ptr(sp), "pv");
                    break;
                }
                case IR_LOAD_OUTER: {
                    auto ov_arr = LLVMBuildLoad2(b, ptr, byte_gep(vals[ins.args[0]], (SQInteger)offsetof(SQClosure, _outervalues), "ovp"), "ov");
                    auto ov_sp = byte_gep(ov_arr, ins.imm_i * (SQInteger)sizeof(SQObjectPtr), "osp");
                    auto outer_p = LLVMBuildLoad2(b, ptr, slot_val_ptr(ov_sp), "op");
                    auto vp = LLVMBuildLoad2(b, ptr, byte_gep(outer_p, (SQInteger)offsetof(SQOuter, _valptr), "vpp"), "vp");
                    vals[id] = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(vp), "ot");
                    box_vals[id] = LLVMBuildLoad2(b, word, slot_val_ptr(vp), "ov");
                    break;
                }
                case IR_BOX: {
                    auto bp = get_boxed_pair(ins.args[0]);
                    vals[id] = LLVMConstInt(tag_ty, (unsigned long long)ins.imm_i, false);
                    box_vals[id] = bp.second;
                    break;
                }
                case IR_GUARD_EPOCH: {
                    auto ep_p = ptr_const((uintptr_t)&F.ss->_jit_class_epoch);
                    auto cur_ep = LLVMBuildLoad2(b, word, ep_p, "ep");
                    emit_guard(LLVMBuildICmp(b, LLVMIntEQ, cur_ep, integer((SQInteger)F.compiled_epoch), "epok"), ins.deopt_id);
                    break;
                }
                case IR_GUARD_TRUE:
                    emit_guard(vals[ins.args[0]], ins.deopt_id);
                    break;
                case IR_GUARD_TAG: {
                    auto bp = get_boxed_pair(ins.args[0]);
                    emit_guard(LLVMBuildICmp(b, LLVMIntEQ, bp.first, LLVMConstInt(tag_ty, (unsigned long long)ins.imm_i, false), "tok"), ins.deopt_id);
                    if(ins.ty == T_INT) vals[id] = bp.second;
                    else if(ins.ty == T_FLOAT) vals[id] = LLVMBuildBitCast(b, bp.second, real, "uf");
                    else if(ins.ty == T_BOOL) vals[id] = LLVMBuildICmp(b, LLVMIntNE, bp.second, integer(0), "ub");
                    else vals[id] = LLVMBuildIntToPtr(b, bp.second, ptr, "up");
                    break;
                }
                case IR_GUARD_NUM_F: {
                    auto bp = get_boxed_pair(ins.args[0]);
                    auto is_f = LLVMBuildICmp(b, LLVMIntEQ, bp.first, LLVMConstInt(tag_ty, OT_FLOAT, false), "isf");
                    auto is_i = LLVMBuildICmp(b, LLVMIntEQ, bp.first, LLVMConstInt(tag_ty, OT_INTEGER, false), "isi");
                    emit_guard(LLVMBuildOr(b, is_f, is_i, "isn"), ins.deopt_id);
                    vals[id] = LLVMBuildSelect(b, is_f, LLVMBuildBitCast(b, bp.second, real, "fv"), LLVMBuildSIToFP(b, bp.second, real, "iv"), "nf");
                    break;
                }
                case IR_GUARD_CLASS: {
                    auto cp = LLVMBuildLoad2(b, ptr, byte_gep(vals[ins.args[0]], (SQInteger)offsetof(SQInstance, _class), "cp"), "cls");
                    auto ok = LLVMBuildICmp(b, LLVMIntEQ, cp, ptr_const((uintptr_t)ins.cls), "cm");
                    for(SQClass *ec : ins.extra_cls) {
                        ok = LLVMBuildOr(b, ok, LLVMBuildICmp(b, LLVMIntEQ, cp, ptr_const((uintptr_t)ec), "cme"), "cmo");
                    }
                    emit_guard(ok, ins.deopt_id);
                    break;
                }
                case IR_GUARD_CLO_PROTO: {
                    auto cptr = vals[ins.args[0]];
                    auto fpp = LLVMBuildLoad2(b, ptr, byte_gep(cptr, (SQInteger)offsetof(SQClosure, _function), "fpp"), "fp");
                    auto envp = LLVMBuildLoad2(b, ptr, byte_gep(cptr, (SQInteger)offsetof(SQClosure, _env), "ep"), "env");
                    emit_guard(LLVMBuildAnd(b,
                        LLVMBuildICmp(b, LLVMIntEQ, fpp, ptr_const(ins.imm_ptr), "pm"),
                        LLVMBuildICmp(b, LLVMIntEQ, envp, LLVMConstNull(ptr), "ne"), "cpok"), ins.deopt_id);
                    break;
                }
                case IR_IS_TRUTHY: {
                    auto bp = get_boxed_pair(ins.args[0]);
                    auto is_null = LLVMBuildICmp(b, LLVMIntEQ, bp.first, LLVMConstInt(tag_ty, OT_NULL, false), "zn");
                    auto is_f = LLVMBuildICmp(b, LLVMIntEQ, bp.first, LLVMConstInt(tag_ty, OT_FLOAT, false), "zf");
                    auto is_i_or_b = LLVMBuildOr(b,
                        LLVMBuildICmp(b, LLVMIntEQ, bp.first, LLVMConstInt(tag_ty, OT_INTEGER, false), "zi"),
                        LLVMBuildICmp(b, LLVMIntEQ, bp.first, LLVMConstInt(tag_ty, OT_BOOL, false), "zb"), "zib");
                    auto f_nz = LLVMBuildFCmp(b, LLVMRealUNE, LLVMBuildBitCast(b, bp.second, real, "zfv"), LLVMConstReal(real, 0.0), "zfnz");
                    auto i_nz = LLVMBuildICmp(b, LLVMIntNE, bp.second, integer(0), "zinz");
                    vals[id] = LLVMBuildSelect(b, is_null, LLVMConstInt(i1, 0, false),
                               LLVMBuildSelect(b, is_f, f_nz,
                               LLVMBuildSelect(b, is_i_or_b, i_nz, LLVMConstInt(i1, 1, false), "tr1"), "tr2"), "tr");
                    break;
                }
                case IR_IADD: vals[id] = LLVMBuildAdd(b, vals[ins.args[0]], vals[ins.args[1]], "ia"); break;
                case IR_ISUB: vals[id] = LLVMBuildSub(b, vals[ins.args[0]], vals[ins.args[1]], "is"); break;
                case IR_IMUL: vals[id] = LLVMBuildMul(b, vals[ins.args[0]], vals[ins.args[1]], "im"); break;
                case IR_IDIV: vals[id] = LLVMBuildSDiv(b, vals[ins.args[0]], vals[ins.args[1]], "id"); break;
                case IR_IMOD: vals[id] = LLVMBuildSRem(b, vals[ins.args[0]], vals[ins.args[1]], "ir"); break;
                case IR_INEG: vals[id] = LLVMBuildSub(b, integer(0), vals[ins.args[0]], "in"); break;
                case IR_FADD: vals[id] = sqjit_llvm_float_binary(b, LLVMFAdd, vals[ins.args[0]], vals[ins.args[1]]); break;
                case IR_FSUB: vals[id] = sqjit_llvm_float_binary(b, LLVMFSub, vals[ins.args[0]], vals[ins.args[1]]); break;
                case IR_FMUL: vals[id] = sqjit_llvm_float_binary(b, LLVMFMul, vals[ins.args[0]], vals[ins.args[1]]); break;
                case IR_FDIV: vals[id] = sqjit_llvm_float_binary(b, LLVMFDiv, vals[ins.args[0]], vals[ins.args[1]]); break;
                case IR_FNEG: vals[id] = LLVMBuildFNeg(b, vals[ins.args[0]], "fn"); break;
                case IR_ITOF: vals[id] = LLVMBuildSIToFP(b, vals[ins.args[0]], real, "i2f"); break;
                case IR_FTOI: vals[id] = LLVMBuildFPToSI(b, vals[ins.args[0]], word, "f2i"); break;
                case IR_ICMP: vals[id] = LLVMBuildICmp(b, (LLVMIntPredicate)ins.subop, vals[ins.args[0]], vals[ins.args[1]], "ic"); break;
                case IR_FLOAT_ORDER:
                    vals[id] = sqjit_llvm_float_order(b, word, ins.subop, vals[ins.args[0]],
                                                       vals[ins.args[1]], vals[ins.args[2]]);
                    break;
                case IR_FCMP: vals[id] = LLVMBuildFCmp(b, (LLVMRealPredicate)ins.subop, vals[ins.args[0]], vals[ins.args[1]], "fc"); break;
                case IR_NOT:  vals[id] = LLVMBuildNot(b, vals[ins.args[0]], "nt"); break;
                case IR_SELECT: vals[id] = LLVMBuildSelect(b, vals[ins.args[0]], vals[ins.args[1]], vals[ins.args[2]], "sel"); break;
                case IR_FMIN:
                case IR_FMAX:
                    vals[id] = sqjit_llvm_extreme(b, ins.op == IR_FMIN, vals[ins.args[0]], vals[ins.args[1]]);
                    break;
                case IR_ICLAMP:
                case IR_FCLAMP:
                    vals[id] = sqjit_llvm_clamp(b, vals[ins.args[0]], vals[ins.args[1]], vals[ins.args[2]],
                                              ins.op == IR_ICLAMP);
                    break;
                case IR_FLERP:
                    vals[id] = LLVMBuildFAdd(b, vals[ins.args[0]], LLVMBuildFMul(b, LLVMBuildFSub(b, vals[ins.args[1]], vals[ins.args[0]], "ld"), vals[ins.args[2]], "lm"), "lr");
                    break;
                case IR_ISFINITE: {
                    auto d = LLVMBuildFSub(b, vals[ins.args[0]], vals[ins.args[0]], "fd");
                    vals[id] = LLVMBuildFCmp(b, LLVMRealOEQ, d, LLVMConstReal(real, 0.0), "isfin");
                    break;
                }
                case IR_ISNAN:
                    vals[id] = LLVMBuildFCmp(b, LLVMRealUNO, vals[ins.args[0]], vals[ins.args[0]], "isnan");
                    break;
                case IR_MATH1: {
                    uintptr_t fn_addr = 0;
                    switch(ins.subop) {
                    case IRM_SQRT:  fn_addr = (uintptr_t)&ir_math_sqrt; break;
                    case IRM_SIN:   fn_addr = (uintptr_t)&ir_math_sin; break;
                    case IRM_COS:   fn_addr = (uintptr_t)&ir_math_cos; break;
                    case IRM_TAN:   fn_addr = (uintptr_t)&ir_math_tan; break;
                    case IRM_ASIN:  fn_addr = (uintptr_t)&ir_math_asin; break;
                    case IRM_ACOS:  fn_addr = (uintptr_t)&ir_math_acos; break;
                    case IRM_ATAN:  fn_addr = (uintptr_t)&ir_math_atan; break;
                    case IRM_EXP:   fn_addr = (uintptr_t)&ir_math_exp; break;
                    case IRM_LOG:   fn_addr = (uintptr_t)&ir_math_log; break;
                    case IRM_LOG10: fn_addr = (uintptr_t)&ir_math_log10; break;
                    case IRM_FLOOR: fn_addr = (uintptr_t)&ir_math_floor; break;
                    case IRM_CEIL:  fn_addr = (uintptr_t)&ir_math_ceil; break;
                    case IRM_FABS:  fn_addr = (uintptr_t)&ir_math_fabs; break;
                    case IRM_TANH:  fn_addr = (uintptr_t)&ir_math_tanh; break;
                    default: return false;
                    }
                    vals[id] = helper_call(fn_addr, real, {vals[ins.args[0]]});
                    break;
                }
                case IR_MATH2: {
                    uintptr_t fn_addr = (ins.subop == IRM_ATAN2) ? (uintptr_t)&ir_math_atan2
                                      : (ins.subop == IRM_POW)   ? (uintptr_t)&ir_math_pow
                                                                 : (uintptr_t)&ir_math_hypot;
                    vals[id] = helper_call(fn_addr, real, {vals[ins.args[0]], vals[ins.args[1]]});
                    break;
                }
                case IR_NEW_INST: {
                    vals[id] = helper_call((uintptr_t)&ir_alloc_inst, ptr, {ptr_const((uintptr_t)ins.cls)});
                    auto oit = owned_alloc_slot.find(id);
                    if(oit != owned_alloc_slot.end()) {
                        store_boxed_to_slot(oit->second, LLVMConstInt(tag_ty, OT_INSTANCE, false),
                                            LLVMBuildPtrToInt(b, vals[id], word, "ni2i"));
                    }
                    break;
                }
                case IR_GET_FIELD: {
                    auto fsp = byte_gep(vals[ins.args[0]], (SQInteger)offsetof(SQInstance, _values) + ins.field_idx * (SQInteger)sizeof(SQObjectPtr), "fsp");
                    auto raw_t = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(fsp), "ft");
                    auto raw_v = LLVMBuildLoad2(b, word, slot_val_ptr(fsp), "fv");
                    if(only_scalar_use[id] && !used_in_deopt[id]) {
                        // Fast path: value is only ever consumed by scalar unbox guards (OT_FLOAT/INT/BOOL)
                        // and not directly in any deopt snapshot; an OT_WEAKREF tag will naturally fail the guard!
                        vals[id] = raw_t;
                        box_vals[id] = raw_v;
                    } else {
                        // Dereference OT_WEAKREF transparently (matches Squirrel's _realval)!
                        auto is_wr = LLVMBuildICmp(b, LLVMIntEQ, raw_t, LLVMConstInt(tag_ty, OT_WEAKREF, false), "iwr");
                        auto wr_bb = LLVMAppendBasicBlockInContext(c, fn, "gf_wr");
                        auto dn_bb = LLVMAppendBasicBlockInContext(c, fn, "gf_dn");
                        LLVMBasicBlockRef from_bb = LLVMGetInsertBlock(b);
                        LLVMBuildCondBr(b, is_wr, wr_bb, dn_bb);
                        LLVMPositionBuilderAtEnd(b, wr_bb);
                        auto wr_p = LLVMBuildIntToPtr(b, raw_v, ptr, "wrp");
                        auto obj_p = byte_gep(wr_p, (SQInteger)offsetof(SQWeakRef, _obj), "wro");
                        auto dr_t = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(obj_p), "wrt");
                        auto dr_v = LLVMBuildLoad2(b, word, slot_val_ptr(obj_p), "wrv");
                        LLVMBuildBr(b, dn_bb);
                        LLVMPositionBuilderAtEnd(b, dn_bb);
                        auto pt = LLVMBuildPhi(b, tag_ty, "gft");
                        auto pv = LLVMBuildPhi(b, word, "gfv");
                        LLVMValueRef tvs[2] = {raw_t, dr_t};
                        LLVMValueRef vvs[2] = {raw_v, dr_v};
                        LLVMBasicBlockRef pbs[2] = {from_bb, wr_bb};
                        LLVMAddIncoming(pt, tvs, pbs, 2);
                        LLVMAddIncoming(pv, vvs, pbs, 2);
                        vals[id] = pt;
                        box_vals[id] = pv;
                    }
                    auto oit = owned_alloc_slot.find(id);
                    if(oit != owned_alloc_slot.end()) {
                        store_boxed_to_slot(oit->second, vals[id], box_vals[id]);
                    }
                    break;
                }
                case IR_SET_FIELD: {
                    auto fsp = byte_gep(vals[ins.args[0]], (SQInteger)offsetof(SQInstance, _values) + ins.field_idx * (SQInteger)sizeof(SQObjectPtr), "fsp");
                    auto bp = get_boxed_pair(ins.args[1]);
                    store_boxed_to_slot(fsp, bp.first, bp.second);
                    break;
                }
                case IR_INPLACE_SET_INST: {
                    auto fsp = byte_gep(vals[ins.args[0]], (SQInteger)offsetof(SQInstance, _values) + ins.field_idx * (SQInteger)sizeof(SQObjectPtr), "fsp");
                    auto old_t = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(fsp), "rft");
                    auto is_inst = LLVMBuildICmp(b, LLVMIntEQ, old_t, LLVMConstInt(tag_ty, OT_INSTANCE, false), "rfii");
                    auto chk_bb = LLVMAppendBasicBlockInContext(c, fn, "rf_chk");
                    auto use_bb = LLVMAppendBasicBlockInContext(c, fn, "rf_use");
                    auto alc_bb = LLVMAppendBasicBlockInContext(c, fn, "rf_alc");
                    auto dn_bb  = LLVMAppendBasicBlockInContext(c, fn, "rf_dn");
                    LLVMBuildCondBr(b, is_inst, chk_bb, alc_bb);

                    LLVMPositionBuilderAtEnd(b, chk_bb);
                    auto old_p = LLVMBuildLoad2(b, ptr, slot_val_ptr(fsp), "rfo");
                    auto old_cls = LLVMBuildLoad2(b, ptr, byte_gep(old_p, (SQInteger)offsetof(SQInstance, _class), "rfcp"), "rfc");
                    auto old_ref = LLVMBuildLoad2(b, word, byte_gep(old_p, (SQInteger)offsetof(SQRefCounted, _uiRef), "rfrp"), "rfr");
                    auto old_wr = LLVMBuildLoad2(b, ptr, byte_gep(old_p, (SQInteger)offsetof(SQRefCounted, _weakref), "rfwp"), "rfw");
                    auto ok = LLVMBuildAnd(b, LLVMBuildAnd(b,
                        LLVMBuildICmp(b, LLVMIntEQ, old_cls, ptr_const((uintptr_t)ins.cls), "rfoc"),
                        LLVMBuildICmp(b, LLVMIntEQ, old_ref, integer(1), "rfor"), "rfo1"),
                        LLVMBuildICmp(b, LLVMIntEQ, old_wr, LLVMConstNull(ptr), "rfow"), "rfok");
                    LLVMBuildCondBr(b, ok, use_bb, alc_bb);

                    LLVMPositionBuilderAtEnd(b, use_bb);
                    for(size_t f = 1; f < ins.args.size(); ++f) {
                        auto ofsp = byte_gep(old_p, (SQInteger)offsetof(SQInstance, _values) + (SQInteger)(f - 1) * (SQInteger)sizeof(SQObjectPtr), "ofsp");
                        auto bp = get_boxed_pair(ins.args[f]);
                        null_slot_fast(ofsp);
                        LLVMBuildStore(b, bp.first, slot_type_ptr(ofsp));
                        LLVMBuildStore(b, bp.second, slot_val_ptr(ofsp));
                    }
                    LLVMBuildBr(b, dn_bb);

                    LLVMPositionBuilderAtEnd(b, alc_bb);
                    auto new_p = helper_call((uintptr_t)&ir_alloc_inst, ptr, {ptr_const((uintptr_t)ins.cls)});
                    for(size_t f = 1; f < ins.args.size(); ++f) {
                        auto nfsp = byte_gep(new_p, (SQInteger)offsetof(SQInstance, _values) + (SQInteger)(f - 1) * (SQInteger)sizeof(SQObjectPtr), "nfsp");
                        auto bp = get_boxed_pair(ins.args[f]);
                        LLVMBuildStore(b, bp.first, slot_type_ptr(nfsp));
                        LLVMBuildStore(b, bp.second, slot_val_ptr(nfsp));
                    }
                    auto nrp = byte_gep(new_p, (SQInteger)offsetof(SQRefCounted, _uiRef), "nrp");
                    LLVMBuildStore(b, LLVMBuildAdd(b, LLVMBuildLoad2(b, word, nrp, "nr"), integer(1), "nr1"), nrp);
                    null_slot_fast(fsp);
                    LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_INSTANCE, false), slot_type_ptr(fsp));
                    LLVMBuildStore(b, new_p, slot_val_ptr(fsp));
                    LLVMBuildBr(b, dn_bb);

                    LLVMPositionBuilderAtEnd(b, dn_bb);
                    break;
                }
                case IR_NEW_TABLE: {
                    vals[id] = helper_call((uintptr_t)&ir_alloc_table, ptr, {ptr_const((uintptr_t)F.ss), integer(ins.imm_i)});
                    auto oit = owned_alloc_slot.find(id);
                    if(oit != owned_alloc_slot.end()) {
                        store_boxed_to_slot(oit->second, LLVMConstInt(tag_ty, OT_TABLE, false),
                                            LLVMBuildPtrToInt(b, vals[id], word, "nt2i"));
                    }
                    break;
                }
                case IR_TABLE_SETK: {
                    auto bp = get_boxed_pair(ins.args[1]);
                    store_boxed_to_slot(tmp_slot, bp.first, bp.second);
                    helper_call((uintptr_t)&ir_table_newslot, void_ty, {vals[ins.args[0]], ptr_const((uintptr_t)ins.key), tmp_slot});
                    null_slot_fast(tmp_slot);
                    break;
                }
                case IR_TABLE_GETK: {
                    auto found = helper_call((uintptr_t)&ir_table_get, word, {vals[ins.args[0]], ptr_const((uintptr_t)ins.key), tmp_slot});
                    if(ins.deopt_id >= 0) {
                        emit_guard(LLVMBuildICmp(b, LLVMIntNE, found, integer(0), "tgf"), ins.deopt_id);
                    }
                    vals[id] = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(tmp_slot), "tgt");
                    box_vals[id] = LLVMBuildLoad2(b, word, slot_val_ptr(tmp_slot), "tgv");
                    auto oit = owned_alloc_slot.find(id);
                    if(oit != owned_alloc_slot.end()) {
                        store_boxed_to_slot(oit->second, vals[id], box_vals[id]);
                    }
                    null_slot_fast(tmp_slot);
                    break;
                }
                case IR_CLASS_GETK: {
                    auto found = helper_call((uintptr_t)&ir_class_get, word, {vals[ins.args[0]], ptr_const((uintptr_t)ins.key), tmp_slot});
                    if(ins.deopt_id >= 0) {
                        emit_guard(LLVMBuildICmp(b, LLVMIntNE, found, integer(0), "cgf"), ins.deopt_id);
                    }
                    vals[id] = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(tmp_slot), "cgt");
                    box_vals[id] = LLVMBuildLoad2(b, word, slot_val_ptr(tmp_slot), "cgv");
                    auto oit = owned_alloc_slot.find(id);
                    if(oit != owned_alloc_slot.end()) {
                        store_boxed_to_slot(oit->second, vals[id], box_vals[id]);
                    }
                    null_slot_fast(tmp_slot);
                    break;
                }
                case IR_INSTANCEOF: {
                    auto lbp = get_boxed_pair(ins.args[0]);
                    auto rbp = get_boxed_pair(ins.args[1]);
                    emit_guard(LLVMBuildICmp(b, LLVMIntEQ, rbp.first, LLVMConstInt(tag_ty, OT_CLASS, false), "ioc"), ins.deopt_id);
                    auto is_inst = LLVMBuildICmp(b, LLVMIntEQ, lbp.first, LLVMConstInt(tag_ty, OT_INSTANCE, false), "ioi");
                    auto chk_bb = LLVMAppendBasicBlockInContext(c, fn, "io_chk");
                    auto dn_bb = LLVMAppendBasicBlockInContext(c, fn, "io_dn");
                    LLVMBasicBlockRef from_bb = LLVMGetInsertBlock(b);
                    LLVMBuildCondBr(b, is_inst, chk_bb, dn_bb);
                    LLVMPositionBuilderAtEnd(b, chk_bb);
                    auto lp = LLVMBuildIntToPtr(b, lbp.second, ptr, "iolp");
                    auto lcls = LLVMBuildLoad2(b, ptr, byte_gep(lp, (SQInteger)offsetof(SQInstance, _class), "iocp"), "iolc");
                    auto rcls = LLVMBuildIntToPtr(b, rbp.second, ptr, "iorc");
                    auto eq = LLVMBuildICmp(b, LLVMIntEQ, lcls, rcls, "ioeq");
                    auto base_p = LLVMBuildLoad2(b, ptr, byte_gep(lcls, (SQInteger)offsetof(SQClass, _base), "iobp"), "iob");
                    // If not equal and has a superclass, deopt to full walk
                    auto need_super = LLVMBuildAnd(b, LLVMBuildNot(b, eq, "ioneq"), LLVMBuildICmp(b, LLVMIntNE, base_p, LLVMConstNull(ptr), "iohs"), "ions");
                    emit_guard(LLVMBuildNot(b, need_super, "ionos"), ins.deopt_id);
                    LLVMBasicBlockRef chk_end = LLVMGetInsertBlock(b);
                    LLVMBuildBr(b, dn_bb);
                    LLVMPositionBuilderAtEnd(b, dn_bb);
                    auto phi = LLVMBuildPhi(b, i1, "iores");
                    LLVMValueRef pv[2] = {LLVMConstInt(i1, 0, false), eq};
                    LLVMBasicBlockRef pb[2] = {from_bb, chk_end};
                    LLVMAddIncoming(phi, pv, pb, 2);
                    vals[id] = phi;
                    break;
                }
                case IR_EQ_NULL: {
                    auto bp = get_boxed_pair(ins.args[0]);
                    auto eq = LLVMBuildICmp(b, LLVMIntEQ, bp.first, LLVMConstInt(tag_ty, OT_NULL, false), "eqn");
                    vals[id] = ins.subop ? LLVMBuildNot(b, eq, "nen") : eq;
                    break;
                }
                case IR_TYPEOF_IS: {
                    auto bp = get_boxed_pair(ins.args[0]);
                    auto eq = LLVMBuildICmp(b, LLVMIntEQ, bp.first, LLVMConstInt(tag_ty, (unsigned long long)ins.imm_i, false), "teq");
                    vals[id] = ins.subop ? LLVMBuildNot(b, eq, "tne") : eq;
                    break;
                }
                case IR_ARR_LEN:
                    vals[id] = LLVMBuildLoad2(b, word, byte_gep(vals[ins.args[0]], SQArray::RawSizeOffset(), "aszp"), "asz");
                    break;
                case IR_ARR_GET: {
                    auto ap = vals[ins.args[0]];
                    auto idx = vals[ins.args[1]];
                    auto sz = LLVMBuildLoad2(b, word, byte_gep(ap, SQArray::RawSizeOffset(), "aszp"), "asz");
                    emit_guard(LLVMBuildICmp(b, LLVMIntULT, idx, sz, "ab"), ins.deopt_id);
                    auto vp = LLVMBuildLoad2(b, ptr, byte_gep(ap, SQArray::RawValuesOffset(), "avpp"), "avp");
                    auto off = LLVMBuildMul(b, idx, integer((SQInteger)sizeof(SQObjectPtr)), "aoff");
                    auto esp = LLVMBuildGEP2(b, i8, vp, &off, 1, "esp");
                    vals[id] = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(esp), "et");
                    box_vals[id] = LLVMBuildLoad2(b, word, slot_val_ptr(esp), "ev");
                    auto oit = owned_alloc_slot.find(id);
                    if(oit != owned_alloc_slot.end()) {
                        store_boxed_to_slot(oit->second, vals[id], box_vals[id]);
                    }
                    break;
                }
                case IR_CALL_DIRECT: {
                    SQFunctionProto *known_fp = (SQFunctionProto *)ins.imm_ptr;
                    // The direct call uses scratch arguments and cannot
                    // keep a coroutine's real call frame across suspension.
                    if(sqjit_llvm_may_suspend(known_fp)) {
                        auto root = ptr_const((uintptr_t)_thread(F.root_proto->_sharedstate->_root_vm));
                        emit_guard(LLVMBuildICmp(b, LLVMIntEQ, vm_p, root, "rootvm"), ins.deopt_id);
                    }
                    SQInteger nargs = (SQInteger)ins.args.size() - 1;
                    SQInteger tmp_off = F.root_proto->_stacksize;
                    auto clo_ptr = vals[ins.args[0]];
                    auto newbase = LLVMBuildAdd(b, sbase_v, integer(tmp_off), "cnb");
                    auto stk_sz = LLVMBuildLoad2(b, word, byte_gep(vm_p, (SQInteger)offsetof(SQVM, _stack) + SQObjectPtrVec::RawSizeOffset(), "sszp"), "ssz");
                    SQInteger fss_k = known_fp ? known_fp->_stacksize : (nargs + 16);
                    auto need_stk = LLVMBuildAdd(b, newbase, integer(fss_k + MIN_STACK_OVERHEAD), "cnd");
                    auto has_stk = LLVMBuildICmp(b, LLVMIntSLE, need_stk, stk_sz, "hstk");
                    auto grow_bb = LLVMAppendBasicBlockInContext(c, fn, "cgrow");
                    auto args_bb = LLVMAppendBasicBlockInContext(c, fn, "cargs");
                    LLVMBuildCondBr(b, has_stk, args_bb, grow_bb);
                    LLVMPositionBuilderAtEnd(b, grow_bb);
                    helper_call((uintptr_t)&ir_ensure_stack, void_ty, {vm_p, LLVMBuildAdd(b, newbase, integer(fss_k + MIN_STACK_OVERHEAD + 16), "cnd2")});
                    reload_svals();
                    LLVMBuildBr(b, args_bb);

                    LLVMPositionBuilderAtEnd(b, args_bb);
                    for(SQInteger a = 0; a < nargs; ++a) {
                        auto bp = get_boxed_pair(ins.args[1 + a]);
                        store_boxed_to_slot(stack_slot_ptr(LLVMBuildAdd(b, newbase, integer(a), "cai")), bp.first, bp.second);
                    }
                    null_slot_fast(call_res);

                    auto done_bb = LLVMAppendBasicBlockInContext(c, fn, "cdone");
                    if(known_fp && nargs == known_fp->_nparameters) {
                        // Inline JIT-to-JIT direct-call fast path (no C++ wrapper call on hot path)!
                        auto chk2_bb = LLVMAppendBasicBlockInContext(c, fn, "dc2");
                        auto chk3_bb = LLVMAppendBasicBlockInContext(c, fn, "dc3");
                        auto fast_bb = LLVMAppendBasicBlockInContext(c, fn, "dcf");
                        auto slow_bb = LLVMAppendBasicBlockInContext(c, fn, "dcs");
                        auto dh = LLVMBuildLoad2(b, word, byte_gep(vm_p, (SQInteger)offsetof(SQVM, _debughook), "dhp"), "dh");
                        auto fp_p = ptr_const((uintptr_t)known_fp);
                        auto jit_p = LLVMBuildLoad2(b, ptr, byte_gep(fp_p, (SQInteger)offsetof(SQFunctionProto, _jit), "jitp"), "jit");
                        auto ok1 = LLVMBuildAnd(b,
                            LLVMBuildICmp(b, LLVMIntEQ, dh, integer(0), "nodh"),
                            LLVMBuildICmp(b, LLVMIntNE, jit_p, LLVMConstNull(ptr), "hjit"), "ok1");
                        LLVMBuildCondBr(b, ok1, chk2_bb, slow_bb);

                        LLVMPositionBuilderAtEnd(b, chk2_bb);
                        auto nat_p = LLVMBuildLoad2(b, ptr, byte_gep(jit_p, (SQInteger)offsetof(SQJitProto, _entry), "natp"), "nat");
                        LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntNE, nat_p, LLVMConstNull(ptr), "hnat"), chk3_bb, slow_bb);

                        LLVMPositionBuilderAtEnd(b, chk3_bb);
                        auto dfn_p = LLVMBuildLoad2(b, ptr, byte_gep(nat_p, (SQInteger)offsetof(SQJitNative, _direct_entry), "dfnp"), "dfn");
                        auto css_p = byte_gep(vm_p, (SQInteger)offsetof(SQVM, _callsstacksize), "cssp");
                        auto css = LLVMBuildLoad2(b, word, css_p, "css");
                        auto acss = LLVMBuildLoad2(b, word, byte_gep(vm_p, (SQInteger)offsetof(SQVM, _alloccallsstacksize), "acssp"), "acss");
                        auto nnat_p = byte_gep(vm_p, (SQInteger)offsetof(SQVM, _nnativecalls), "nnatp");
                        auto nnat = LLVMBuildLoad2(b, word, nnat_p, "nnat");
                        auto fit = LLVMBuildAnd(b,
                            LLVMBuildAnd(b,
                                LLVMBuildICmp(b, LLVMIntNE, dfn_p, LLVMConstNull(ptr), "hdfn"),
                                LLVMBuildICmp(b, LLVMIntSLT, css, acss, "csf"), "f1"),
                            LLVMBuildICmp(b, LLVMIntSLT, nnat, integer(MAX_NATIVE_CALLS - 1), "nnf"), "f2");
                        LLVMBuildCondBr(b, fit, fast_bb, slow_bb);

                        LLVMPositionBuilderAtEnd(b, fast_bb);
                        auto sb_p = byte_gep(vm_p, (SQInteger)offsetof(SQVM, _stackbase), "sbp");
                        auto top_p = byte_gep(vm_p, (SQInteger)offsetof(SQVM, _top), "topp");
                        auto ci_vp = byte_gep(vm_p, (SQInteger)offsetof(SQVM, ci), "civp");
                        auto prev_sb = LLVMBuildLoad2(b, word, sb_p, "psb");
                        auto prev_top = LLVMBuildLoad2(b, word, top_p, "ptop");
                        auto newtop = LLVMBuildAdd(b, newbase, integer(known_fp->_stacksize), "ntop");
                        auto cstk = LLVMBuildLoad2(b, ptr, byte_gep(vm_p, (SQInteger)offsetof(SQVM, _callsstack), "cstkp"), "cstk");
                        auto ci_off = LLVMBuildMul(b, css, integer((SQInteger)sizeof(SQVM::CallInfo)), "cio");
                        auto nci = LLVMBuildGEP2(b, i8, cstk, &ci_off, 1, "nci");
                        LLVMBuildStore(b, LLVMBuildTrunc(b, LLVMBuildSub(b, newbase, prev_sb, "dsb"), i32, "dsb32"),
                                       byte_gep(nci, (SQInteger)offsetof(SQVM::CallInfo, _prevstkbase), "psbp"));
                        LLVMBuildStore(b, LLVMBuildTrunc(b, LLVMBuildSub(b, prev_top, prev_sb, "dtop"), i32, "dtop32"),
                                       byte_gep(nci, (SQInteger)offsetof(SQVM::CallInfo, _prevtop), "ptopp"));
                        LLVMBuildStore(b, LLVMConstInt(i32, 0, false), byte_gep(nci, (SQInteger)offsetof(SQVM::CallInfo, _etraps), "etp"));
                        LLVMBuildStore(b, LLVMConstInt(i32, 1, false), byte_gep(nci, (SQInteger)offsetof(SQVM::CallInfo, _ncalls), "ncp"));
                        LLVMBuildStore(b, LLVMConstNull(ptr), byte_gep(nci, (SQInteger)offsetof(SQVM::CallInfo, _generator), "gp"));
                        LLVMBuildStore(b, integer(0), byte_gep(nci, (SQInteger)offsetof(SQVM::CallInfo, _root), "rp"));
                        LLVMBuildStore(b, LLVMConstInt(i32, -1, true), byte_gep(nci, (SQInteger)offsetof(SQVM::CallInfo, _target), "tgp"));
                        LLVMBuildStore(b, ptr_const((uintptr_t)known_fp->_literals), byte_gep(nci, (SQInteger)offsetof(SQVM::CallInfo, _literals), "clitp"));
                        LLVMBuildStore(b, ptr_const((uintptr_t)known_fp->_instructions), byte_gep(nci, (SQInteger)offsetof(SQVM::CallInfo, _ip), "cipp"));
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

                        LLVMTypeRef dargs[4] = {ptr, ptr, word, ptr};
                        auto dfty = LLVMFunctionType(word, dargs, 4, false);
                        LLVMValueRef dv[4] = {vm_p, clo_ptr, newbase, call_res};
                        auto st = LLVMBuildCall2(b, dfty, dfn_p, dv, 4, "dst");
                        LLVMBuildStore(b, nnat, nnat_p);

                        auto oo = LLVMBuildLoad2(b, ptr, byte_gep(vm_p, (SQInteger)offsetof(SQVM, _openouters), "oop"), "oo");
                        auto fast_ret = LLVMBuildAnd(b,
                            LLVMBuildICmp(b, LLVMIntEQ, st, integer(SQ_JIT_NATIVE_RETURNED), "isret"),
                            LLVMBuildICmp(b, LLVMIntEQ, oo, LLVMConstNull(ptr), "nooo"), "fr");
                        auto fpop_bb = LLVMAppendBasicBlockInContext(c, fn, "dcfp");
                        auto epil_bb = LLVMAppendBasicBlockInContext(c, fn, "dce");
                        LLVMBuildCondBr(b, fast_ret, fpop_bb, epil_bb);

                        LLVMPositionBuilderAtEnd(b, fpop_bb);
                        auto cstk2 = LLVMBuildLoad2(b, ptr, byte_gep(vm_p, (SQInteger)offsetof(SQVM, _callsstack), "cstk2p"), "cstk2");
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

                        LLVMPositionBuilderAtEnd(b, epil_bb);
                        auto eok = helper_call((uintptr_t)&ir_direct_call_epilogue, word, {vm_p, clo_ptr, newbase, integer(nargs), st, call_res});
                        reload_svals();
                        LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntNE, eok, integer(0), "eokb"), done_bb, err_bb);

                        LLVMPositionBuilderAtEnd(b, slow_bb);
                        auto sok = helper_call((uintptr_t)&ir_call_closure_direct, word, {vm_p, clo_ptr, newbase, integer(nargs), call_res});
                        reload_svals();
                        LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntNE, sok, integer(0), "sokb"), done_bb, err_bb);
                    } else {
                        auto ok = helper_call((uintptr_t)&ir_call_closure_direct, word,
                                              {vm_p, clo_ptr, newbase, integer(nargs), call_res});
                        reload_svals();
                        LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "co"), done_bb, err_bb);
                    }

                    LLVMPositionBuilderAtEnd(b, done_bb);
                    for(SQInteger a = 0; a < nargs; ++a) {
                        null_slot_fast(stack_slot_ptr(LLVMBuildAdd(b, newbase, integer(a), "cai")));
                    }
                    vals[id] = LLVMBuildLoad2(b, tag_ty, slot_type_ptr(call_res), "crt");
                    box_vals[id] = LLVMBuildLoad2(b, word, slot_val_ptr(call_res), "crv");
                    auto oit = owned_alloc_slot.find(id);
                    if(oit != owned_alloc_slot.end()) {
                        store_boxed_to_slot(oit->second, vals[id], box_vals[id]);
                    }
                    break;
                }
                case IR_BR:
                    LLVMBuildBr(b, llvm_bbs[ins.succ0]);
                    break;
                case IR_CONDBR:
                    LLVMBuildCondBr(b, vals[ins.args[0]], llvm_bbs[ins.succ0], llvm_bbs[ins.succ1]);
                    break;
                case IR_RET: {
                    auto bp = get_boxed_pair(ins.args[0]);
                    store_boxed_to_slot(out_p, bp.first, bp.second);
                    null_slot_fast(call_res);
                    for(LLVMValueRef oa : owned_allocas) null_slot_fast(oa);
                    LLVMBuildRet(b, integer(SQ_JIT_NATIVE_RETURNED));
                    break;
                }
                case IR_DEOPT:
                    LLVMBuildBr(b, deopt_bbs[ins.deopt_id]);
                    break;
                default:
                    return false;
                }
            }
            if(!LLVMGetBasicBlockTerminator(LLVMGetInsertBlock(b))) {
                LLVMBuildUnreachable(b);
            }
            block_exit_bbs[bb] = LLVMGetInsertBlock(b);
        }

        // Wire incoming edges for all LLVM PHI nodes!
        for(IRBlockId bb : rpo) {
            for(IRVal id : F.blocks[bb].insns) {
                const IRInst &ins = F.insts[id];
                if(ins.dead || ins.op != IR_PHI) continue;
                for(size_t k = 0; k < ins.args.size(); ++k) {
                    IRBlockId pred = ins.phi_preds[k];
                    if(!F.blocks[pred].reachable || !block_exit_bbs[pred]) continue;
                    LLVMBasicBlockRef pred_lbb = block_exit_bbs[pred];
                    IRVal av = ins.args[k];
                    if(ins.ty == T_BOXED) {
                        LLVMValueRef tv = nullptr, vv = nullptr;
                        if(av >= 0 && F.insts[av].ty == T_BOXED) { tv = vals[av]; vv = box_vals[av]; }
                        else {
                            // Scalar/null constant or fallback
                            tv = LLVMConstInt(tag_ty, OT_NULL, false);
                            vv = integer(0);
                        }
                        if(!tv || !vv) {
                            fail_msg = "boxed phi v" + std::to_string(id) + " missing in pred " + std::to_string(pred) +
                                       " av=" + std::to_string(av);
                            return false;
                        }
                        LLVMAddIncoming(vals[id], &tv, &pred_lbb, 1);
                        LLVMAddIncoming(box_vals[id], &vv, &pred_lbb, 1);
                    } else {
                        LLVMValueRef av_l = (av >= 0) ? vals[av] : nullptr;
                        if(!av_l) {
                            fail_msg = "unboxed phi v" + std::to_string(id) + " missing in pred " + std::to_string(pred) +
                                       " av=" + std::to_string(av);
                            return false;
                        }
                        LLVMAddIncoming(vals[id], &av_l, &pred_lbb, 1);
                    }
                }
            }
        }

        // Emit cold deopt stubs, sharing one epilogue block to avoid O(deopts * owned_allocas) IR bloat!
        LLVMBasicBlockRef deopt_epilogue_bb = nullptr;
        auto get_deopt_epilogue = [&]() -> LLVMBasicBlockRef {
            if(!deopt_epilogue_bb) {
                deopt_epilogue_bb = LLVMAppendBasicBlockInContext(c, fn, "deopt_epilogue");
            }
            return deopt_epilogue_bb;
        };
        for(size_t d = 0; d < F.deopts.size(); ++d) {
            if(!deopt_emit[d]) continue;
            LLVMPositionBuilderAtEnd(b, deopt_bbs[d]);
            const DeoptInfo &di = F.deopts[d];
            if(di.frames.empty()) {
                LLVMBuildUnreachable(b);
                continue;
            }
            // 1. Materialize any virtual instances/tables referenced by this deopt site!
            //    Instances first (scalar fields only), then tables (which may hold virtual instances).
            std::unordered_map<IRVal, LLVMValueRef> vmap;
            for(int pass = 0; pass < 2; ++pass) {
                for(const auto &vo : di.virtual_objs) {
                    if((pass == 0 && vo.is_table) || (pass == 1 && !vo.is_table)) continue;
                    if(!vo.is_table) {
                        auto ip_v = helper_call((uintptr_t)&ir_alloc_inst, ptr, {ptr_const((uintptr_t)vo.cls)});
                        for(size_t f = 0; f < vo.field_vals.size(); ++f) {
                            auto fsp = byte_gep(ip_v, (SQInteger)offsetof(SQInstance, _values) + (SQInteger)f * (SQInteger)sizeof(SQObjectPtr), "dfsp");
                            auto bp = get_boxed_pair(vo.field_vals[f], &vmap);
                            store_boxed_to_slot_cold(fsp, bp.first, bp.second);
                        }
                        vmap[vo.alloc_val] = ip_v;
                    } else {
                        auto tp_v = helper_call((uintptr_t)&ir_alloc_table, ptr, {ptr_const((uintptr_t)F.ss), integer((SQInteger)vo.table_entries.size() + 2)});
                        for(const auto &te : vo.table_entries) {
                            auto bp = get_boxed_pair(te.second, &vmap);
                            store_boxed_to_slot_cold(tmp_slot, bp.first, bp.second);
                            helper_call((uintptr_t)&ir_table_newslot, void_ty, {tp_v, ptr_const((uintptr_t)te.first), tmp_slot});
                            store_boxed_to_slot_cold(tmp_slot, LLVMConstInt(tag_ty, OT_NULL, false), integer(0));
                        }
                        vmap[vo.alloc_val] = tp_v;
                    }
                }
            }

            // 2. Write root frame registers into vm->_stack[sbase + r] and replay pending PREPCALLKs
            const DeoptFrame &f0 = di.frames[0];
            for(const auto &rv : f0.regs) {
                if(rv.first < f0.proto->_nparameters) continue; // params already live in stack
                auto bp = get_boxed_pair(rv.second, &vmap);
                store_boxed_to_slot_cold(stack_slot_ptr(LLVMBuildAdd(b, sbase_v, integer(rv.first), "dr")), bp.first, bp.second);
            }
            for(const auto &pp : f0.pending_preps) {
                auto bp = get_boxed_pair(pp.recv_val, &vmap);
                store_boxed_to_slot_cold(tmp_slot, bp.first, bp.second);
                helper_call((uintptr_t)&ir_replay_prepcall, void_ty,
                            {vm_p, sbase_v, integer(pp.fn_reg), tmp_slot, ptr_const((uintptr_t)pp.key)});
                store_boxed_to_slot_cold(tmp_slot, LLVMConstInt(tag_ty, OT_NULL, false), integer(0));
            }
            if(di.frames.size() == 1) {
                helper_call((uintptr_t)&ir_assign_scalar, void_ty, {out_p, integer(OT_INTEGER), integer(f0.ip)});
                LLVMBuildBr(b, get_deopt_epilogue());
                continue;
            }

            // 3. Multi-frame deopt: sync root ci->_ip and push/tail each inlined frame!
            if(!di.frames[1].is_tailcall) {
                auto ci_p = LLVMBuildLoad2(b, ptr, byte_gep(vm_p, (SQInteger)offsetof(SQVM, ci), "cip"), "ci");
                LLVMBuildStore(b, ptr_const((uintptr_t)&f0.proto->_instructions[f0.ip]),
                               byte_gep(ci_p, (SQInteger)offsetof(SQVM::CallInfo, _ip), "ipp"));
            }
            SQInteger cur_off = f0.proto->_stacksize;
            SQInteger active_off = 0;
            for(size_t k = 1; k < di.frames.size(); ++k) {
                const DeoptFrame &fk = di.frames[k];
                auto child_base = LLVMBuildAdd(b, sbase_v, integer(cur_off), "dcb");
                helper_call((uintptr_t)&ir_ensure_stack, void_ty, {vm_p, LLVMBuildAdd(b, child_base, integer(fk.proto->_stacksize + 8), "dnd")});
                reload_svals();
                for(const auto &rv : fk.regs) {
                    auto bp = get_boxed_pair(rv.second, &vmap);
                    store_boxed_to_slot_cold(stack_slot_ptr(LLVMBuildAdd(b, child_base, integer(rv.first), "dcr")), bp.first, bp.second);
                }
                for(const auto &pp : fk.pending_preps) {
                    auto bp = get_boxed_pair(pp.recv_val, &vmap);
                    store_boxed_to_slot_cold(tmp_slot, bp.first, bp.second);
                    helper_call((uintptr_t)&ir_replay_prepcall, void_ty,
                                {vm_p, child_base, integer(pp.fn_reg), tmp_slot, ptr_const((uintptr_t)pp.key)});
                    store_boxed_to_slot_cold(tmp_slot, LLVMConstInt(tag_ty, OT_NULL, false), integer(0));
                }
                if(fk.is_tailcall) {
                    if(!vals[fk.clo_val]) { fail_msg = "deopt tail missing clo_val"; return false; }
                    helper_call((uintptr_t)&ir_deopt_tail, void_ty,
                                {vm_p, LLVMBuildAdd(b, sbase_v, integer(active_off), "psb"),
                                 child_base, vals[fk.clo_val], integer(fk.ip)});
                } else {
                    if(!vals[fk.clo_val]) { fail_msg = "deopt push missing clo_val"; return false; }
                    helper_call((uintptr_t)&ir_deopt_push, void_ty,
                                {vm_p, child_base, vals[fk.clo_val], integer(fk.call_dst), integer(fk.ip)});
                    active_off = cur_off;
                }
                cur_off += fk.proto->_stacksize;
            }
            helper_call((uintptr_t)&ir_assign_scalar, void_ty, {out_p, integer(OT_INTEGER), integer(-2)});
            LLVMBuildBr(b, get_deopt_epilogue());
        }
        if(deopt_epilogue_bb) {
            LLVMPositionBuilderAtEnd(b, deopt_epilogue_bb);
            store_boxed_to_slot_cold(call_res, LLVMConstInt(tag_ty, OT_NULL, false), integer(0));
            for(LLVMValueRef oa : owned_allocas) store_boxed_to_slot_cold(oa, LLVMConstInt(tag_ty, OT_NULL, false), integer(0));
            LLVMBuildRet(b, integer(SQ_JIT_NATIVE_SIDE_EXIT));
        }
        return true;
    }
};

static bool compile_ir_impl(SQFunctionProto *p, SQObjectPtr * /*entry_stack*/,
                            SQClosure *closure, SQJitNative *native) {
    if(!p || !closure || !native || !p->_jit || !p->_jit->_feedback) return false;
    if(!ir_proto_opcodes_ok(p)) return false;

    SQSharedState *ss = _opt_ss(closure);
    IRFunc F;
    F.root_proto = p;
    F.ss = ss;
    F.compiled_epoch = ss->_jit_class_epoch;

    IRBlockId entry_bb = F.new_block();
    IRVal root_clo = F.emit(entry_bb, IR_K_PTR, T_PTR); // placeholder: replaced by LLVM param 1 in lower
    F.insts[root_clo].op = IR_K_PTR;
    F.insts[root_clo].imm_ptr = 0; // sentinel: root closure param!
    std::vector<IRVal> params(p->_nparameters);
    for(SQInteger a = 0; a < p->_nparameters; ++a) {
        IRVal pv = F.emit(entry_bb, IR_PARAM, T_BOXED);
        F.insts[pv].imm_i = a;
        params[a] = pv;
    }

    IRBuilder builder(F);
    builder.ssa.seal_block(entry_bb);
    const char *tr = std::getenv("SQGI_JIT_IR_TRACE");
    bool trace_ir = (tr && (tr[0] == '1' || tr[0] == '2'));
    bool dump_llvm = (tr && tr[0] == '2');
    const char *pname = (sq_type(p->_name) == OT_STRING) ? _stringval(p->_name) : "<anon>";
    if(!builder.emit_frame(p, closure, root_clo, params, entry_bb, -1, -1, 255, false, 0)) {
        if(trace_ir) {
            std::fprintf(stderr, "[sqjit-ir] BAIL '%s' in '%s' ip=%lld op=%lld reason=%s (nodes=%zu)\n",
                         pname, builder.fail_proto ? builder.fail_proto : pname,
                         (long long)builder.fail_ip, (long long)builder.fail_op,
                         builder.fail_reason ? builder.fail_reason : "emit_frame", F.insts.size());
        }
        return false;
    }

    // Run 2 rounds of Guard Elimination + Folding + PHI Unboxing + Unified Instance/Table SROA!
    opt_guards_and_fold(F);
    opt_escape_and_sroa(F);
    opt_guards_and_fold(F);
    opt_escape_and_sroa(F);
    opt_guards_and_fold(F);
    opt_dce(F);

    std::vector<IRBlockId> rpo;
    compute_rpo_and_dom(F, rpo);
    if(rpo.empty()) return false;
    bool has_ret = false;
    bool has_call_direct = false;
    bool has_work = false;
    for(IRBlockId bb : rpo) {
        for(IRVal id : F.blocks[bb].insns) {
            if(F.insts[id].dead) continue;
            IROp op = F.insts[id].op;
            if(op == IR_RET) has_ret = true;
            else if(op == IR_CALL_DIRECT) has_call_direct = true;
            else if(op == IR_FADD || op == IR_FSUB || op == IR_FMUL || op == IR_FDIV ||
                    op == IR_IADD || op == IR_ISUB || op == IR_IMUL || op == IR_IDIV ||
                    op == IR_GET_FIELD || op == IR_SET_FIELD || op == IR_INPLACE_SET_INST ||
                    op == IR_MATH1 || op == IR_MATH2) has_work = true;
        }
    }
    if(!has_ret) return false;
    // Pure out-of-line call trampolines (no inlined math/field work) are faster in sqjit_llvm_general's
    // inline direct-call fast path than going through C++ ir_call_closure_direct.
    if(has_call_direct && !has_work && rpo.size() <= 2) return false;

    std::unique_ptr<IRArtifact> artifact(new IRArtifact());
    LLVMErrorRef jit_err = nullptr;
    artifact->shared_jit = sqgi_llvm::get_or_create_shared_jit(sqjit_context(ss), &jit_err);
    if(jit_err) { LLVMConsumeError(jit_err); return false; }
    if(!artifact->shared_jit) return false;
    LLVMOrcLLJITRef jit = artifact->shared_jit->jit;
    if(!jit) return false;

    for(SQClass *cls : F.tracked_classes) {
        cls->_jit_tracked = true;
        F.needs_epoch = true;
    }
    for(SQFunctionProto *tp : F.tracked_protos) {
        tp->_jit_tracked = true;
        F.needs_epoch = true;
    }

    sqgi_llvm::ModuleBuilder ir("sqjit_ir");
    auto c = ir.c;
    auto mod = ir.module;
    auto b = ir.b;
    auto alloca_b = ir.alloca_b;

    LLVMTypeRef word = LLVMInt64TypeInContext(c);
    LLVMTypeRef i32  = LLVMInt32TypeInContext(c);
    LLVMTypeRef i8   = LLVMInt8TypeInContext(c);
    LLVMTypeRef i1   = LLVMInt1TypeInContext(c);
    LLVMTypeRef real = LLVMDoubleTypeInContext(c);
    LLVMTypeRef ptr  = LLVMPointerTypeInContext(c, 0);
    LLVMTypeRef void_ty = LLVMVoidTypeInContext(c);
    LLVMTypeRef tag_ty = (sizeof(SQObjectType) == 4) ? i32 : word;

    std::string dir_name = artifact->shared_jit->unique_symbol("sqjit_ir_dir");
    std::string wrap_name = dir_name + "_wrap";

    LLVMTypeRef dir_params[4] = {ptr, ptr, word, ptr};
    LLVMTypeRef dir_fn_ty = LLVMFunctionType(word, dir_params, 4, false);
    LLVMValueRef fn = LLVMAddFunction(mod, dir_name.c_str(), dir_fn_ty);

    LLVMBasicBlockRef pro_bb = LLVMAppendBasicBlockInContext(c, fn, "pro");
    LLVMBasicBlockRef err_bb = LLVMAppendBasicBlockInContext(c, fn, "err");
    LLVMBasicBlockRef gfail_bb = LLVMAppendBasicBlockInContext(c, fn, "gfail");

    LLVMPositionBuilderAtEnd(alloca_b, pro_bb);
    auto svals_alloca = LLVMBuildAlloca(alloca_b, ptr, "svals");
    auto tmp_slot = LLVMBuildAlloca(alloca_b, LLVMArrayType2(i8, sizeof(SQObjectPtr)), "tslot");
    LLVMSetAlignment(tmp_slot, alignof(SQObjectPtr));
    auto call_res = LLVMBuildAlloca(alloca_b, LLVMArrayType2(i8, sizeof(SQObjectPtr)), "cres");
    LLVMSetAlignment(call_res, alignof(SQObjectPtr));

    IRToLLVM lowerer{F, c, mod, b, alloca_b, word, i32, i8, i1, real, ptr, void_ty, tag_ty,
                     fn, LLVMGetParam(fn, 0), LLVMGetParam(fn, 1), LLVMGetParam(fn, 2), LLVMGetParam(fn, 3),
                     svals_alloca, tmp_slot, call_res, err_bb, gfail_bb, {}, {}, {}, {}, {}, {}, {}, {}};

    bool ok = lowerer.lower(rpo);
    if(!ok) {
        if(trace_ir) std::fprintf(stderr, "[sqjit-ir] LOWER_FAIL '%s': %s\n", pname, lowerer.fail_msg.c_str());
        return false;
    }

    // Finish prologue -> entry guards -> branch to llvm_bbs[0]
    LLVMPositionBuilderAtEnd(b, pro_bb);
    LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_NULL, false), lowerer.slot_type_ptr(tmp_slot));
    LLVMBuildStore(b, lowerer.integer(0), lowerer.slot_val_ptr(tmp_slot));
    LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_NULL, false), lowerer.slot_type_ptr(call_res));
    LLVMBuildStore(b, lowerer.integer(0), lowerer.slot_val_ptr(call_res));
    for(LLVMValueRef oa : lowerer.owned_allocas) {
        LLVMBuildStore(b, LLVMConstInt(tag_ty, OT_NULL, false), lowerer.slot_type_ptr(oa));
        LLVMBuildStore(b, lowerer.integer(0), lowerer.slot_val_ptr(oa));
    }
    lowerer.reload_svals();

    auto guard_entry = [&](LLVMValueRef cond) {
        auto nxt = LLVMAppendBasicBlockInContext(c, fn, "eok");
        LLVMBuildCondBr(b, cond, nxt, gfail_bb);
        LLVMPositionBuilderAtEnd(b, nxt);
    };
    if(F.needs_epoch) {
        auto ep = LLVMBuildLoad2(b, word, lowerer.ptr_const((uintptr_t)&ss->_jit_class_epoch), "ep");
        guard_entry(LLVMBuildICmp(b, LLVMIntEQ, ep, lowerer.integer((SQInteger)F.compiled_epoch), "epok"));
    }
    LLVMBuildBr(b, lowerer.llvm_bbs[0]);

    LLVMPositionBuilderAtEnd(b, gfail_bb);
    LLVMBuildRet(b, lowerer.integer(SQ_JIT_NATIVE_GUARD_FAILED));

    LLVMPositionBuilderAtEnd(b, err_bb);
    lowerer.null_slot_fast(call_res);
    for(LLVMValueRef oa : lowerer.owned_allocas) lowerer.null_slot_fast(oa);
    LLVMBuildRet(b, lowerer.integer(SQ_JIT_NATIVE_ERROR));

    // Standard wrapper function (SQObjectPtr *stack, SQObjectPtr *out, SQClosure *clo) -> SQInteger
    LLVMTypeRef wrap_params[3] = {ptr, ptr, ptr};
    LLVMValueRef wrap_fn = LLVMAddFunction(mod, wrap_name.c_str(), LLVMFunctionType(word, wrap_params, 3, false));
    LLVMBasicBlockRef wb = LLVMAppendBasicBlockInContext(c, wrap_fn, "entry");
    LLVMPositionBuilderAtEnd(b, wb);
    if(F.uses_float) {
        auto fp_ok = lowerer.helper_call((uintptr_t)&ir_fp_env_safe, word, {});
        auto ok_bb = LLVMAppendBasicBlockInContext(c, wrap_fn, "fp_ok");
        auto fail_bb = LLVMAppendBasicBlockInContext(c, wrap_fn, "fp_fail");
        LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntNE, fp_ok, lowerer.integer(0), "fpok"), ok_bb, fail_bb);
        LLVMPositionBuilderAtEnd(b, fail_bb);
        LLVMBuildRet(b, lowerer.integer(SQ_JIT_NATIVE_GUARD_FAILED));
        LLVMPositionBuilderAtEnd(b, ok_bb);
    }
    auto ctx_p = lowerer.ptr_const((uintptr_t)&sqjit_context(ss));
    auto vm_val = LLVMBuildLoad2(b, ptr, lowerer.byte_gep(ctx_p, (SQInteger)offsetof(SQJitContext, active_vm), "vmp"), "vm");
    auto sb_val = LLVMBuildLoad2(b, word, lowerer.byte_gep(vm_val, (SQInteger)offsetof(SQVM, _stackbase), "sbp"), "sb");
    LLVMValueRef wargs[4] = {vm_val, LLVMGetParam(wrap_fn, 2), sb_val, LLVMGetParam(wrap_fn, 1)};
    LLVMBuildRet(b, LLVMBuildCall2(b, dir_fn_ty, fn, wargs, 4, "res"));

    char *verr = nullptr;
    if(LLVMVerifyModule(mod, LLVMReturnStatusAction, &verr)) {
        if(trace_ir || sqjit_diag_trace_enabled(p)) {
            std::fprintf(stderr, "[sqjit-ir] VERIFY_FAIL '%s': %s\n", pname, verr ? verr : "(null)");
        }
        if(verr) LLVMDisposeMessage(verr);
        return false;
    }
    if(trace_ir) {
        size_t n_ni = 0, n_cd = 0, n_ip = 0;
        for(IRBlockId bb : rpo) for(IRVal id : F.blocks[bb].insns) {
            if(F.insts[id].dead) continue;
            if(F.insts[id].op == IR_NEW_INST || F.insts[id].op == IR_NEW_TABLE) ++n_ni;
            else if(F.insts[id].op == IR_CALL_DIRECT) ++n_cd;
            else if(F.insts[id].op == IR_INPLACE_SET_INST) ++n_ip;
        }
        std::fprintf(stderr, "[sqjit-ir] COMPILED '%s' (blocks=%zu, insts=%zu, deopts=%zu, alloc=%zu, calls=%zu, inplace=%zu, owned=%zu)\n",
                     pname, rpo.size(), F.insts.size(), F.deopts.size(), n_ni, n_cd, n_ip, lowerer.owned_allocas.size());
        if(dump_llvm && (std::strcmp(pname, "get_len") == 0 || std::strcmp(pname, "outer_call") == 0)) {
            LLVMDumpModule(mod);
        }
    }
    if(verr) LLVMDisposeMessage(verr);

    checked_ir(artifact->shared_jit->run_o1_passes(mod));
    auto tsm = ir.take_module();

    LLVMOrcExecutorAddress wrap_addr = 0, dir_addr = 0;
    {
        std::lock_guard<std::mutex> lock(artifact->shared_jit->mutex);
        artifact->rt = LLVMOrcJITDylibCreateResourceTracker(LLVMOrcLLJITGetMainJITDylib(jit));
        checked_ir(sqgi_llvm::add_module_with_rt(jit, artifact->rt, tsm, artifact->shared_jit->get_target_machine_locked()));
        checked_ir(LLVMOrcLLJITLookup(jit, &wrap_addr, wrap_name.c_str()));
        checked_ir(LLVMOrcLLJITLookup(jit, &dir_addr, dir_name.c_str()));
    }

    native->_code.SetExternal((void *)(uintptr_t)wrap_addr, artifact.release(), IRArtifact::release);
    native->_direct_entry = (void *)(uintptr_t)dir_addr;
    native->_general_tier = SQ_JIT_GENERAL_SSA;
    native->_requires_vm_frame = true;
    native->_stack_live_slots = p->_stacksize;
    native->_stack_storage_slots = p->_stacksize;
    return true;
}

} // namespace

SQJitCompileResult sqjit_ir_compile(SQFunctionProto *p, SQObjectPtr *entry_stack,
                                    SQClosure *closure, SQJitNative *native) {
    try {
        if(compile_ir_impl(p, entry_stack, closure, native))
            return SQJitCompileResult::Success(SQ_JIT_BACKEND_LLVM);
    } catch(const std::exception &) {
    }
    return SQJitCompileResult();
}

