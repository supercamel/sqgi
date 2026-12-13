// LLVM lowering for a closed graph of arena objects.
#include "sqjit_arena_runtime.inc"
#include "sqjit_arena_plan.inc"

struct LLVMArenaUnit {
    static constexpr bool extended = false;
    LLVMValueRef fn = nullptr;
    LLVMTypeRef fn_type = nullptr;
};

struct LLVMArenaPlan : SQJitArenaPlan<LLVMArenaUnit> {
    bool Emit(SQFunctionProto *p, SQJitNative *native, SQJitCompileAttempt &attempt);
};

static bool compile_arena_objects(SQFunctionProto *p, SQObjectPtr *stack, SQClosure *closure,
                                  SQJitNative *native, SQJitCompileAttempt &attempt, const SQJitScalarInlinePlan &inlining) {
    LLVMArenaPlan plan;
    if(!plan.Analyze(p, stack, closure, native, attempt)) return false;
    if(inlining.Lowered()) {
        plan.func_bindings.insert(plan.func_bindings.end(), inlining.bindings.begin(), inlining.bindings.end());
        plan.num_bindings.insert(plan.num_bindings.end(), inlining.numeric_bindings.begin(), inlining.numeric_bindings.end());
    }
    return plan.Emit(p, native, attempt);
}

bool LLVMArenaPlan::Emit(SQFunctionProto *p, SQJitNative *native, SQJitCompileAttempt &attempt)
{
    // Build LLVM IR module!
    std::unique_ptr<Artifact> artifact(new Artifact);
    for(auto &ci : classes) artifact->class_bindings.push_back(ci.binding);
    artifact->bindings = std::move(func_bindings);
    artifact->numeric_bindings = std::move(num_bindings);

    LLVMErrorRef jit_err = LLVMErrorSuccess;
    artifact->shared_jit = sqgi_llvm::get_or_create_shared_jit(sqjit_context(p->_sharedstate), &jit_err);
    checked(jit_err);
    LLVMOrcLLJITRef jit = artifact->shared_jit->jit;
    const std::string entry_name = artifact->shared_jit->unique_symbol("sqjit_arena");

    IR ir;
    auto c = ir.context;
    auto b = ir.b;
    auto word = LLVMInt64TypeInContext(c);
    auto byte = LLVMInt8TypeInContext(c);
    auto real = LLVMDoubleTypeInContext(c);
    auto pointer = LLVMPointerTypeInContext(c, 0);
    auto void_ty = LLVMVoidTypeInContext(c);
    auto integer = [&](SQInteger v) { return LLVMConstInt(word, (uint64_t)v, true); };
    auto ptr_const = [&](uintptr_t addr) { return LLVMConstIntToPtr(integer((SQInteger)addr), pointer); };
    auto byte_gep = [&](LLVMBuilderRef bb, LLVMValueRef base, SQInteger off, const char *nm) {
        LLVMValueRef o = integer(off);
        return LLVMBuildGEP2(bb, byte, base, &o, 1, nm);
    };

    SQInteger stride = 1 + max_fields;

    // Declare all internal unit functions: i64 fn(ptr arena, ptr fail_flag, i64 depth, i64 arg0, ..., i64 argK)
    for(size_t uid = 0; uid < units.size(); ++uid) {
        auto &u = units[uid];
        std::vector<LLVMTypeRef> ptys = {pointer, pointer, word};
        for(SQInteger a = 0; a < u.proto->_nparameters; ++a) ptys.push_back(word);
        u.fn_type = LLVMFunctionType(word, ptys.data(), (unsigned)ptys.size(), false);
        std::string uname = entry_name + "_u" + std::to_string(uid);
        u.fn = LLVMAddFunction(ir.module, uname.c_str(), u.fn_type);
        LLVMSetLinkage(u.fn, LLVMInternalLinkage);
    }

    // Cache for polymorphic method dispatchers: (mask, method_name, nargs) -> (fn, fn_type)
    struct DispatchKey {
        uint32_t mask;
        SQString *mname;
        SQInteger nargs;
        bool operator<(const DispatchKey &o) const {
            if(mask != o.mask) return mask < o.mask;
            if(mname != o.mname) return mname < o.mname;
            return nargs < o.nargs;
        }
    };
    std::map<DispatchKey, std::pair<LLVMValueRef, LLVMTypeRef>> dispatchers;

    auto get_or_build_dispatcher = [&](uint32_t mask, SQString *mname, SQInteger nargs) -> std::pair<LLVMValueRef, LLVMTypeRef> {
        DispatchKey dk{mask, mname, nargs};
        auto it = dispatchers.find(dk);
        if(it != dispatchers.end()) return it->second;
        std::vector<LLVMTypeRef> ptys = {pointer, pointer, word};
        for(SQInteger a = 0; a < nargs; ++a) ptys.push_back(word);
        auto fty = LLVMFunctionType(word, ptys.data(), (unsigned)ptys.size(), false);
        std::string dname = entry_name + "_disp_" + std::to_string(dispatchers.size());
        auto dfn = LLVMAddFunction(ir.module, dname.c_str(), fty);
        LLVMSetLinkage(dfn, LLVMInternalLinkage);
        dispatchers[dk] = {dfn, fty};

        // Emit dispatcher body immediately using a separate temporary builder.
        LLVMBuilderRef db = LLVMCreateBuilderInContext(c);
        auto entry_bb = LLVMAppendBasicBlockInContext(c, dfn, "entry");
        auto fail_bb = LLVMAppendBasicBlockInContext(c, dfn, "fail");
        auto ok_bb = LLVMAppendBasicBlockInContext(c, dfn, "dispatch");
        LLVMPositionBuilderAtEnd(db, fail_bb);
        LLVMBuildStore(db, LLVMConstInt(byte, 1, false), LLVMGetParam(dfn, 1));
        LLVMBuildRet(db, integer(0));

        LLVMPositionBuilderAtEnd(db, entry_bb);
        auto this_idx = LLVMGetParam(dfn, 3);
        auto depth_v = LLVMGetParam(dfn, 2);
        auto non_null = LLVMBuildICmp(db, LLVMIntNE, this_idx, integer(0), "nn");
        auto depth_ok = LLVMBuildICmp(db, LLVMIntSLT, depth_v, integer(512), "dok");
        LLVMBuildCondBr(db, LLVMBuildAnd(db, non_null, depth_ok, "valid"), ok_bb, fail_bb);

        LLVMPositionBuilderAtEnd(db, ok_bb);
        auto arena_p = LLVMGetParam(dfn, 0);
        auto mem_ptr_gep = byte_gep(db, arena_p, offsetof(SQJitObjArena, obj_mem), "omp");
        auto obj_mem = LLVMBuildLoad2(db, pointer, mem_ptr_gep, "om");
        auto off = LLVMBuildMul(db, this_idx, integer(stride), "off");
        auto kid_ptr = LLVMBuildGEP2(db, word, obj_mem, &off, 1, "kidp");
        auto kid_val = LLVMBuildLoad2(db, word, kid_ptr, "kid");

        unsigned num_cases = 0;
        for(size_t k = 0; k < classes.size(); ++k) if(mask & (1u << k)) ++num_cases;
        auto next_depth = LLVMBuildAdd(db, depth_v, integer(1), "nd");
        auto sw = LLVMBuildSwitch(db, kid_val, fail_bb, num_cases);
        for(size_t k = 0; k < classes.size(); ++k) {
            if(!(mask & (1u << k))) continue;
            auto case_bb = LLVMAppendBasicBlockInContext(c, dfn, ("k" + std::to_string(k)).c_str());
            LLVMAddCase(sw, integer((SQInteger)k), case_bb);
            LLVMPositionBuilderAtEnd(db, case_bb);
            SQInteger muid = classes[k].method_unit[mname];
            std::vector<LLVMValueRef> cargs = {arena_p, LLVMGetParam(dfn, 1), next_depth};
            for(SQInteger a = 0; a < nargs; ++a) cargs.push_back(LLVMGetParam(dfn, 3 + a));
            auto rv = LLVMBuildCall2(db, units[muid].fn_type, units[muid].fn, cargs.data(), (unsigned)cargs.size(), "rv");
            LLVMBuildRet(db, rv);
        }
        LLVMDisposeBuilder(db);
        return {dfn, fty};
    };

    // Cache for array sort helpers (using Squirrel's exact _hsort algorithm calling cmp_uid directly!).
    std::map<SQInteger, std::pair<LLVMValueRef, LLVMTypeRef>> sort_helpers;
    auto get_or_build_sort = [&](SQInteger cmp_uid) -> std::pair<LLVMValueRef, LLVMTypeRef> {
        auto it = sort_helpers.find(cmp_uid);
        if(it != sort_helpers.end()) return it->second;
        LLVMTypeRef ptys[] = {pointer, pointer, word, word}; // arena, fail, depth, arr_idx
        auto fty = LLVMFunctionType(word, ptys, 4, false);
        std::string sname = entry_name + "_sort_" + std::to_string(cmp_uid);
        auto sfn = LLVMAddFunction(ir.module, sname.c_str(), fty);
        LLVMSetLinkage(sfn, LLVMInternalLinkage);
        sort_helpers[cmp_uid] = {sfn, fty};

        // Also build sift_down(arena, fail, depth, data_ptr, root, bottom) -> void
        LLVMTypeRef sd_ptys[] = {pointer, pointer, word, pointer, word, word};
        auto sd_ty = LLVMFunctionType(void_ty, sd_ptys, 6, false);
        std::string sd_name = sname + "_sift";
        auto sd_fn = LLVMAddFunction(ir.module, sd_name.c_str(), sd_ty);
        LLVMSetLinkage(sd_fn, LLVMInternalLinkage);

        LLVMBuilderRef sb = LLVMCreateBuilderInContext(c);
        {
            auto entry = LLVMAppendBasicBlockInContext(c, sd_fn, "entry");
            auto cond_bb = LLVMAppendBasicBlockInContext(c, sd_fn, "cond");
            auto body_bb = LLVMAppendBasicBlockInContext(c, sd_fn, "body");
            auto one_child = LLVMAppendBasicBlockInContext(c, sd_fn, "one");
            auto two_child = LLVMAppendBasicBlockInContext(c, sd_fn, "two");
            auto cmp_root = LLVMAppendBasicBlockInContext(c, sd_fn, "cmp_root");
            auto swap_bb = LLVMAppendBasicBlockInContext(c, sd_fn, "swap");
            auto done_bb = LLVMAppendBasicBlockInContext(c, sd_fn, "done");
            auto fail_bb = LLVMAppendBasicBlockInContext(c, sd_fn, "fail");

            LLVMPositionBuilderAtEnd(sb, fail_bb);
            LLVMBuildStore(sb, LLVMConstInt(byte, 1, false), LLVMGetParam(sd_fn, 1));
            LLVMBuildRetVoid(sb);

            LLVMPositionBuilderAtEnd(sb, entry);
            auto root_slot = LLVMBuildAlloca(sb, word, "root");
            auto maxc_slot = LLVMBuildAlloca(sb, word, "maxc");
            LLVMBuildStore(sb, LLVMGetParam(sd_fn, 4), root_slot);
            LLVMBuildBr(sb, cond_bb);

            LLVMPositionBuilderAtEnd(sb, cond_bb);
            auto cur_root = LLVMBuildLoad2(sb, word, root_slot, "r");
            auto root2 = LLVMBuildShl(sb, cur_root, integer(1), "r2");
            auto bottom = LLVMGetParam(sd_fn, 5);
            LLVMBuildCondBr(sb, LLVMBuildICmp(sb, LLVMIntSLE, root2, bottom, "in_heap"), body_bb, done_bb);

            LLVMPositionBuilderAtEnd(sb, body_bb);
            LLVMBuildCondBr(sb, LLVMBuildICmp(sb, LLVMIntEQ, root2, bottom, "is_last"), one_child, two_child);

            LLVMPositionBuilderAtEnd(sb, one_child);
            LLVMBuildStore(sb, root2, maxc_slot);
            LLVMBuildBr(sb, cmp_root);

            LLVMPositionBuilderAtEnd(sb, two_child);
            auto data_p = LLVMGetParam(sd_fn, 3);
            auto r2p1 = LLVMBuildAdd(sb, root2, integer(1), "r2p1");
            auto va = LLVMBuildLoad2(sb, word, LLVMBuildGEP2(sb, word, data_p, &root2, 1, "pa"), "va");
            auto vb = LLVMBuildLoad2(sb, word, LLVMBuildGEP2(sb, word, data_p, &r2p1, 1, "pb"), "vb");
            LLVMValueRef c1_args[] = {LLVMGetParam(sd_fn, 0), LLVMGetParam(sd_fn, 1), LLVMGetParam(sd_fn, 2), integer(0), va, vb};
            auto c1 = LLVMBuildCall2(sb, units[cmp_uid].fn_type, units[cmp_uid].fn, c1_args, 6, "c1");
            auto f1 = LLVMBuildICmp(sb, LLVMIntNE, LLVMBuildLoad2(sb, byte, LLVMGetParam(sd_fn, 1), "ff1"), LLVMConstInt(byte, 0, false), "failed1");
            auto two_ok = LLVMAppendBasicBlockInContext(c, sd_fn, "two_ok");
            LLVMBuildCondBr(sb, f1, fail_bb, two_ok);
            LLVMPositionBuilderAtEnd(sb, two_ok);
            auto pick = LLVMBuildSelect(sb, LLVMBuildICmp(sb, LLVMIntSGT, c1, integer(0), "gt"), root2, r2p1, "mc");
            LLVMBuildStore(sb, pick, maxc_slot);
            LLVMBuildBr(sb, cmp_root);

            LLVMPositionBuilderAtEnd(sb, cmp_root);
            auto mc = LLVMBuildLoad2(sb, word, maxc_slot, "mcv");
            auto vr = LLVMBuildLoad2(sb, word, LLVMBuildGEP2(sb, word, data_p, &cur_root, 1, "pr"), "vr");
            auto vm = LLVMBuildLoad2(sb, word, LLVMBuildGEP2(sb, word, data_p, &mc, 1, "pm"), "vm");
            LLVMValueRef c2_args[] = {LLVMGetParam(sd_fn, 0), LLVMGetParam(sd_fn, 1), LLVMGetParam(sd_fn, 2), integer(0), vr, vm};
            auto c2 = LLVMBuildCall2(sb, units[cmp_uid].fn_type, units[cmp_uid].fn, c2_args, 6, "c2");
            auto f2 = LLVMBuildICmp(sb, LLVMIntNE, LLVMBuildLoad2(sb, byte, LLVMGetParam(sd_fn, 1), "ff2"), LLVMConstInt(byte, 0, false), "failed2");
            auto c2_ok = LLVMAppendBasicBlockInContext(c, sd_fn, "c2_ok");
            LLVMBuildCondBr(sb, f2, fail_bb, c2_ok);
            LLVMPositionBuilderAtEnd(sb, c2_ok);
            LLVMBuildCondBr(sb, LLVMBuildICmp(sb, LLVMIntSLT, c2, integer(0), "lt"), swap_bb, done_bb);

            LLVMPositionBuilderAtEnd(sb, swap_bb);
            auto self_swap = LLVMBuildICmp(sb, LLVMIntEQ, cur_root, mc, "ss");
            auto do_swap = LLVMAppendBasicBlockInContext(c, sd_fn, "do_swap");
            LLVMBuildCondBr(sb, self_swap, fail_bb, do_swap);
            LLVMPositionBuilderAtEnd(sb, do_swap);
            LLVMBuildStore(sb, vm, LLVMBuildGEP2(sb, word, data_p, &cur_root, 1, "prw"));
            LLVMBuildStore(sb, vr, LLVMBuildGEP2(sb, word, data_p, &mc, 1, "pmw"));
            LLVMBuildStore(sb, mc, root_slot);
            LLVMBuildBr(sb, cond_bb);

            LLVMPositionBuilderAtEnd(sb, done_bb);
            LLVMBuildRetVoid(sb);
        }

        // Build _hsort body in sfn.
        {
            auto entry = LLVMAppendBasicBlockInContext(c, sfn, "entry");
            auto check_len = LLVMAppendBasicBlockInContext(c, sfn, "check_len");
            auto heap_cond = LLVMAppendBasicBlockInContext(c, sfn, "hcond");
            auto heap_body = LLVMAppendBasicBlockInContext(c, sfn, "hbody");
            auto extract_init = LLVMAppendBasicBlockInContext(c, sfn, "einit");
            auto extract_cond = LLVMAppendBasicBlockInContext(c, sfn, "econd");
            auto extract_body = LLVMAppendBasicBlockInContext(c, sfn, "ebody");
            auto done_bb = LLVMAppendBasicBlockInContext(c, sfn, "done");
            auto fail_bb = LLVMAppendBasicBlockInContext(c, sfn, "fail");

            LLVMPositionBuilderAtEnd(sb, fail_bb);
            LLVMBuildStore(sb, LLVMConstInt(byte, 1, false), LLVMGetParam(sfn, 1));
            LLVMBuildRet(sb, integer(0));

            LLVMPositionBuilderAtEnd(sb, entry);
            auto arr_idx = LLVMGetParam(sfn, 3);
            LLVMBuildCondBr(sb, LLVMBuildICmp(sb, LLVMIntNE, arr_idx, integer(0), "ann"), check_len, fail_bb);

            LLVMPositionBuilderAtEnd(sb, check_len);
            auto arena_p = LLVMGetParam(sfn, 0);
            auto nd = LLVMBuildAdd(sb, LLVMGetParam(sfn, 2), integer(1), "nd");
            auto arrs_ptr = LLVMBuildLoad2(sb, pointer, byte_gep(sb, arena_p, offsetof(SQJitObjArena, arrs), "ap"), "arrs");
            auto arr_off = LLVMBuildMul(sb, arr_idx, integer(sizeof(SQJitArenaArr)), "aoff");
            auto arr_p = LLVMBuildGEP2(sb, byte, arrs_ptr, &arr_off, 1, "arrp");
            auto len = LLVMBuildLoad2(sb, word, byte_gep(sb, arr_p, offsetof(SQJitArenaArr, len), "lp"), "len");
            auto data_p = LLVMBuildLoad2(sb, pointer, byte_gep(sb, arr_p, offsetof(SQJitArenaArr, data), "dp"), "data");
            auto i_slot = LLVMBuildAlloca(sb, word, "i");
            auto len_m1 = LLVMBuildSub(sb, len, integer(1), "lm1");
            LLVMBuildStore(sb, LLVMBuildSDiv(sb, len, integer(2), "half"), i_slot);
            LLVMBuildCondBr(sb, LLVMBuildICmp(sb, LLVMIntSGT, len, integer(1), "gt1"), heap_cond, done_bb);

            LLVMPositionBuilderAtEnd(sb, heap_cond);
            auto hi = LLVMBuildLoad2(sb, word, i_slot, "hi");
            LLVMBuildCondBr(sb, LLVMBuildICmp(sb, LLVMIntSGE, hi, integer(0), "hge"), heap_body, extract_init);

            LLVMPositionBuilderAtEnd(sb, heap_body);
            LLVMValueRef sd1_args[] = {arena_p, LLVMGetParam(sfn, 1), nd, data_p, hi, len_m1};
            LLVMBuildCall2(sb, sd_ty, sd_fn, sd1_args, 6, "");
            auto hf = LLVMBuildICmp(sb, LLVMIntNE, LLVMBuildLoad2(sb, byte, LLVMGetParam(sfn, 1), "hff"), LLVMConstInt(byte, 0, false), "hfail");
            auto hnext = LLVMAppendBasicBlockInContext(c, sfn, "hnext");
            LLVMBuildCondBr(sb, hf, fail_bb, hnext);
            LLVMPositionBuilderAtEnd(sb, hnext);
            LLVMBuildStore(sb, LLVMBuildSub(sb, hi, integer(1), "hdec"), i_slot);
            LLVMBuildBr(sb, heap_cond);

            LLVMPositionBuilderAtEnd(sb, extract_init);
            LLVMBuildStore(sb, len_m1, i_slot);
            LLVMBuildBr(sb, extract_cond);

            LLVMPositionBuilderAtEnd(sb, extract_cond);
            auto ei = LLVMBuildLoad2(sb, word, i_slot, "ei");
            LLVMBuildCondBr(sb, LLVMBuildICmp(sb, LLVMIntSGE, ei, integer(1), "ege"), extract_body, done_bb);

            LLVMPositionBuilderAtEnd(sb, extract_body);
            auto z0 = integer(0);
            auto p0 = LLVMBuildGEP2(sb, word, data_p, &z0, 1, "p0");
            auto pi = LLVMBuildGEP2(sb, word, data_p, &ei, 1, "pi");
            auto v0 = LLVMBuildLoad2(sb, word, p0, "v0");
            auto vi = LLVMBuildLoad2(sb, word, pi, "vi");
            LLVMBuildStore(sb, vi, p0);
            LLVMBuildStore(sb, v0, pi);
            auto ei_m1 = LLVMBuildSub(sb, ei, integer(1), "em1");
            LLVMValueRef sd2_args[] = {arena_p, LLVMGetParam(sfn, 1), nd, data_p, z0, ei_m1};
            LLVMBuildCall2(sb, sd_ty, sd_fn, sd2_args, 6, "");
            auto ef = LLVMBuildICmp(sb, LLVMIntNE, LLVMBuildLoad2(sb, byte, LLVMGetParam(sfn, 1), "eff"), LLVMConstInt(byte, 0, false), "efail");
            auto enext = LLVMAppendBasicBlockInContext(c, sfn, "enext");
            LLVMBuildCondBr(sb, ef, fail_bb, enext);
            LLVMPositionBuilderAtEnd(sb, enext);
            LLVMBuildStore(sb, ei_m1, i_slot);
            LLVMBuildBr(sb, extract_cond);

            LLVMPositionBuilderAtEnd(sb, done_bb);
            LLVMBuildRet(sb, arr_idx);
        }
        LLVMDisposeBuilder(sb);
        return {sfn, fty};
    };

    // Emit every unit's LLVM IR body!
    for(size_t uid = 0; uid < units.size(); ++uid) {
        auto &u = units[uid];
        SQFunctionProto *up = u.proto;
        LLVMValueRef fn = u.fn;
        auto entry_bb = LLVMAppendBasicBlockInContext(c, fn, "entry");
        auto fail_bb = LLVMAppendBasicBlockInContext(c, fn, "fail");
        std::vector<LLVMBasicBlockRef> blocks(up->_ninstructions);
        for(SQInteger ip = 0; ip < up->_ninstructions; ++ip) {
            if(!u.state[ip].empty())
                blocks[ip] = LLVMAppendBasicBlockInContext(c, fn, ("ip_" + std::to_string(ip)).c_str());
        }

        LLVMPositionBuilderAtEnd(b, fail_bb);
        LLVMBuildStore(b, LLVMConstInt(byte, 1, false), LLVMGetParam(fn, 1));
        LLVMBuildRet(b, integer(0));

        LLVMPositionBuilderAtEnd(b, entry_bb);
        LLVMValueRef arena_p = LLVMGetParam(fn, 0);
        LLVMValueRef fail_p = LLVMGetParam(fn, 1);
        LLVMValueRef depth_v = LLVMGetParam(fn, 2);

        auto guard = [&](LLVMValueRef cond) {
            auto next = LLVMAppendBasicBlockInContext(c, fn, "ok");
            LLVMBuildCondBr(b, cond, next, fail_bb);
            LLVMPositionBuilderAtEnd(b, next);
        };
        auto check_failed = [&]() {
            auto fv = LLVMBuildLoad2(b, byte, fail_p, "fv");
            guard(LLVMBuildICmp(b, LLVMIntEQ, fv, LLVMConstInt(byte, 0, false), "not_failed"));
        };
        auto helper_call = [&](uintptr_t addr, LLVMTypeRef ret_ty, const std::vector<LLVMValueRef> &args) {
            std::vector<LLVMTypeRef> tys;
            for(auto a : args) tys.push_back(LLVMTypeOf(a));
            auto fty = LLVMFunctionType(ret_ty, tys.data(), (unsigned)tys.size(), false);
            return LLVMBuildCall2(b, fty, ptr_const(addr), const_cast<LLVMValueRef *>(args.data()),
                                  (unsigned)args.size(), ret_ty == void_ty ? "" : "hcall");
        };

        // Recursion depth check.
        guard(LLVMBuildICmp(b, LLVMIntSLT, depth_v, integer(512), "depth_ok"));
        if(u.kind == U_CTOR || u.kind == U_METHOD) {
            guard(LLVMBuildICmp(b, LLVMIntNE, LLVMGetParam(fn, 3), integer(0), "this_nn"));
        }

        std::vector<LLVMValueRef> locals(up->_stacksize);
        for(SQInteger r = 0; r < up->_stacksize; ++r) {
            locals[r] = LLVMBuildAlloca(b, word, ("r" + std::to_string(r)).c_str());
            LLVMBuildStore(b, integer(0), locals[r]);
        }
        for(SQInteger a = 0; a < up->_nparameters; ++a) {
            LLVMBuildStore(b, LLVMGetParam(fn, 3 + a), locals[a]);
        }
        LLVMValueRef tmp_out = LLVMBuildAlloca(b, word, "tmp_out");
        LLVMBuildBr(b, blocks[0]);

        auto load = [&](SQInteger slot) { return LLVMBuildLoad2(b, word, locals[slot], "v"); };
        auto store = [&](SQInteger slot, LLVMValueRef v) { LLVMBuildStore(b, v, locals[slot]); };
        auto lit_bits = [&](SQInteger lidx) -> LLVMValueRef {
            const auto &lv = up->_literals[lidx];
            if(sq_type(lv) == OT_NULL || sq_type(lv) == OT_STRING) return integer(0);
            if(sq_type(lv) == OT_BOOL) return integer(_integer(lv) ? 1 : 0);
            SQInteger bits = 0;
            std::memcpy(&bits, &lv._unVal, sizeof(bits));
            return integer(bits);
        };
        auto field_ptr = [&](LLVMValueRef obj_idx, SQInteger fidx) -> LLVMValueRef {
            guard(LLVMBuildICmp(b, LLVMIntNE, obj_idx, integer(0), "obj_nn"));
            auto omp = byte_gep(b, arena_p, offsetof(SQJitObjArena, obj_mem), "omp");
            auto obj_mem = LLVMBuildLoad2(b, pointer, omp, "om");
            auto off = LLVMBuildAdd(b, LLVMBuildMul(b, obj_idx, integer(stride), "oo"), integer(1 + fidx), "foff");
            return LLVMBuildGEP2(b, word, obj_mem, &off, 1, "fp");
        };
        auto arr_struct_ptr = [&](LLVMValueRef arr_idx) -> LLVMValueRef {
            guard(LLVMBuildICmp(b, LLVMIntNE, arr_idx, integer(0), "arr_nn"));
            auto ap = byte_gep(b, arena_p, offsetof(SQJitObjArena, arrs), "ap");
            auto arrs = LLVMBuildLoad2(b, pointer, ap, "arrs");
            auto aoff = LLVMBuildMul(b, arr_idx, integer(sizeof(SQJitArenaArr)), "aoff");
            return LLVMBuildGEP2(b, byte, arrs, &aoff, 1, "arrp");
        };
        auto emit_cmp = [&](unsigned cmp_op, LLVMValueRef lv, AKind lk, LLVMValueRef rv, AKind rk) -> LLVMValueRef {
            if(lk == AK_FLOAT || rk == AK_FLOAT) {
                auto a = lk == AK_FLOAT ? LLVMBuildBitCast(b, lv, real, "fl") : LLVMBuildSIToFP(b, lv, real, "cl");
                auto z = rk == AK_FLOAT ? LLVMBuildBitCast(b, rv, real, "fr") : LLVMBuildSIToFP(b, rv, real, "cr");
                return sqjit_llvm_float_order(b, word, cmp_op, a, z, lk == rk);
            }
            LLVMIntPredicate pred = cmp_op == CMP_G ? LLVMIntSGT : cmp_op == CMP_GE ? LLVMIntSGE :
                                    cmp_op == CMP_L ? LLVMIntSLT : LLVMIntSLE;
            return LLVMBuildICmp(b, pred, lv, rv, "icmp");
        };

        for(SQInteger ip = 0; ip < up->_ninstructions; ++ip) {
            if(u.state[ip].empty()) continue;
            LLVMPositionBuilderAtEnd(b, blocks[ip]);
            const auto &i = up->_instructions[ip];
            const auto &st = u.state[ip];
            bool terminal = false;

            switch(i.op) {
            case _OP_LINE: break;
            case _OP_JMP:
                LLVMBuildBr(b, blocks[ip + 1 + i._arg1]);
                terminal = true;
                break;
            case _OP_LOADINT: store(i._arg0, integer((SQInt32)i._arg1)); break;
            case _OP_LOADBOOL: store(i._arg0, integer(i._arg1 != 0)); break;
            case _OP_LOADNULLS:
                for(SQInteger n = 0; n < i._arg1; ++n) store(i._arg0 + n, integer(0));
                break;
            case _OP_LOAD: store(i._arg0, lit_bits(i._arg1)); break;
            case _OP_DLOAD: store(i._arg0, lit_bits(i._arg1)); store(i._arg2, lit_bits(i._arg3)); break;
            case _OP_MOVE: store(i._arg0, load(i._arg1)); break;
            case _OP_DMOVE:
                store(i._arg0, load(i._arg1));
                store(i._arg2, load(i._arg3));
                break;
            case _OP_INCL: case _OP_PINCL: {
                auto old = load(i._arg1);
                auto nv = LLVMBuildAdd(b, old, integer((signed char)i._arg3), "inc");
                store(i._arg1, nv);
                if(i._arg0 != 255) store(i._arg0, i.op == _OP_PINCL ? old : nv);
                break;
            }
            case _OP_NEG: {
                if(st[i._arg1].kind == AK_FLOAT) {
                    auto v = LLVMBuildFNeg(b, LLVMBuildBitCast(b, load(i._arg1), real, "fn_in"), "fneg");
                    store(i._arg0, LLVMBuildBitCast(b, v, word, "fn_b"));
                } else {
                    store(i._arg0, LLVMBuildNeg(b, load(i._arg1), "neg"));
                }
                break;
            }
            case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD: {
                auto lk = st[i._arg2].kind, rk = st[i._arg1].kind;
                auto lv = load(i._arg2), rv = load(i._arg1);
                LLVMValueRef res;
                if(lk == AK_FLOAT || rk == AK_FLOAT) {
                    auto fl = lk == AK_FLOAT ? LLVMBuildBitCast(b, lv, real, "fl") : LLVMBuildSIToFP(b, lv, real, "cl");
                    auto fr = rk == AK_FLOAT ? LLVMBuildBitCast(b, rv, real, "fr") : LLVMBuildSIToFP(b, rv, real, "cr");
                    if(i.op == _OP_ADD) res = LLVMBuildFAdd(b, fl, fr, "fadd");
                    else if(i.op == _OP_SUB) res = LLVMBuildFSub(b, fl, fr, "fsub");
                    else if(i.op == _OP_MUL) res = LLVMBuildFMul(b, fl, fr, "fmul");
                    else res = LLVMBuildFDiv(b, fl, fr, "fdiv");
                    res = LLVMBuildBitCast(b, res, word, "fb");
                } else if(i.op == _OP_DIV || i.op == _OP_MOD) {
                    guard(LLVMBuildICmp(b, LLVMIntNE, rv, integer(0), "nz"));
                    auto ovf = LLVMBuildAnd(b,
                        LLVMBuildICmp(b, LLVMIntEQ, lv, integer(INT64_MIN), "min"),
                        LLVMBuildICmp(b, LLVMIntEQ, rv, integer(-1), "m1"), "ovf");
                    guard(LLVMBuildNot(b, ovf, "no_ovf"));
                    res = i.op == _OP_DIV ? LLVMBuildSDiv(b, lv, rv, "sdiv") : LLVMBuildSRem(b, lv, rv, "srem");
                } else if(i.op == _OP_ADD) res = LLVMBuildAdd(b, lv, rv, "add");
                else if(i.op == _OP_SUB) res = LLVMBuildSub(b, lv, rv, "sub");
                else res = LLVMBuildMul(b, lv, rv, "mul");
                store(i._arg0, res);
                break;
            }
            case _OP_BITW: {
                auto lv = load(i._arg2), rv = load(i._arg1);
                LLVMValueRef res;
                if(i._arg3 == BW_AND) res = LLVMBuildAnd(b, lv, rv, "and");
                else if(i._arg3 == BW_OR) res = LLVMBuildOr(b, lv, rv, "or");
                else if(i._arg3 == BW_XOR) res = LLVMBuildXor(b, lv, rv, "xor");
                else {
                    rv = LLVMBuildAnd(b, rv, integer(63), "shift_count");
                    if(i._arg3 == BW_SHIFTL) res = LLVMBuildShl(b, lv, rv, "shl");
                    else if(i._arg3 == BW_SHIFTR) res = LLVMBuildAShr(b, lv, rv, "ashr");
                    else res = LLVMBuildLShr(b, lv, rv, "lshr");
                }
                store(i._arg0, res);
                break;
            }
            case _OP_BWNOT:
                store(i._arg0, LLVMBuildNot(b, load(i._arg1), "bwnot"));
                break;
            case _OP_NOT: {
                LLVMValueRef falsy;
                if(st[i._arg1].kind == AK_FLOAT) {
                    auto fv = LLVMBuildBitCast(b, load(i._arg1), real, "fv");
                    falsy = LLVMBuildFCmp(b, LLVMRealOEQ, fv, LLVMConstReal(real, 0.0), "fz");
                } else {
                    falsy = LLVMBuildICmp(b, LLVMIntEQ, load(i._arg1), integer(0), "iz");
                }
                store(i._arg0, LLVMBuildZExt(b, falsy, word, "not"));
                break;
            }
            case _OP_EQ: case _OP_NE: {
                auto lv = load(i._arg2);
                auto lk = st[i._arg2].kind;
                LLVMValueRef rv;
                AKind rk;
                if(i._arg3) {
                    rv = lit_bits(i._arg1);
                    auto lt = sq_type(up->_literals[i._arg1]);
                    rk = lt == OT_FLOAT ? AK_FLOAT : lt == OT_NULL ? AK_NULL : lt == OT_BOOL ? AK_BOOL : AK_INT;
                } else {
                    rv = load(i._arg1);
                    rk = st[i._arg1].kind;
                }
                LLVMValueRef eqv;
                if((lk == AK_FLOAT || rk == AK_FLOAT) && lk != AK_NULL && rk != AK_NULL) {
                    auto fl = lk == AK_FLOAT ? LLVMBuildBitCast(b, lv, real, "fl") : LLVMBuildSIToFP(b, lv, real, "cl");
                    auto fr = rk == AK_FLOAT ? LLVMBuildBitCast(b, rv, real, "fr") : LLVMBuildSIToFP(b, rv, real, "cr");
                    eqv = LLVMBuildFCmp(b, i.op == _OP_EQ ? LLVMRealOEQ : LLVMRealUNE, fl, fr, "feq");
                } else if((lk == AK_NULL && rk != AK_NULL && rk != AK_OBJ && rk != AK_ARR && rk != AK_TBL) ||
                          (rk == AK_NULL && lk != AK_NULL && lk != AK_OBJ && lk != AK_ARR && lk != AK_TBL)) {
                    // Scalar (int/float/bool) is never equal to null!
                    eqv = LLVMConstInt(LLVMInt1TypeInContext(c), i.op == _OP_EQ ? 0 : 1, false);
                } else {
                    eqv = LLVMBuildICmp(b, i.op == _OP_EQ ? LLVMIntEQ : LLVMIntNE, lv, rv, "eq");
                }
                store(i._arg0, LLVMBuildZExt(b, eqv, word, "eqb"));
                break;
            }
            case _OP_CMP: {
                auto cv = emit_cmp(i._arg3, load(i._arg2), st[i._arg2].kind, load(i._arg1), st[i._arg1].kind);
                store(i._arg0, LLVMBuildZExt(b, cv, word, "cmpb"));
                break;
            }
            case _OP_JCMP: {
                auto cv = emit_cmp(i._arg3, load(i._arg2), st[i._arg2].kind, load(i._arg0), st[i._arg0].kind);
                LLVMBuildCondBr(b, cv, blocks[ip + 1], blocks[ip + 1 + i._arg1]);
                terminal = true;
                break;
            }
            case _OP_JZ: {
                LLVMValueRef truthy;
                if(st[i._arg0].kind == AK_FLOAT) {
                    auto fv = LLVMBuildBitCast(b, load(i._arg0), real, "fv");
                    truthy = LLVMBuildFCmp(b, LLVMRealUNE, fv, LLVMConstReal(real, 0.0), "fnz");
                } else {
                    truthy = LLVMBuildICmp(b, LLVMIntNE, load(i._arg0), integer(0), "inz");
                }
                LLVMBuildCondBr(b, truthy, blocks[ip + 1], blocks[ip + 1 + i._arg1]);
                terminal = true;
                break;
            }
            case _OP_AND: case _OP_OR: {
                LLVMValueRef is_short;
                if(st[i._arg2].kind == AK_FLOAT) {
                    auto fv = LLVMBuildBitCast(b, load(i._arg2), real, "fv");
                    is_short = LLVMBuildFCmp(b, i.op == _OP_AND ? LLVMRealOEQ : LLVMRealUNE, fv, LLVMConstReal(real, 0.0), "fs");
                } else {
                    is_short = LLVMBuildICmp(b, i.op == _OP_AND ? LLVMIntEQ : LLVMIntNE, load(i._arg2), integer(0), "is");
                }
                auto taken = LLVMAppendBasicBlockInContext(c, fn, "short");
                LLVMBuildCondBr(b, is_short, taken, blocks[ip + 1]);
                LLVMPositionBuilderAtEnd(b, taken);
                store(i._arg0, load(i._arg2));
                LLVMBuildBr(b, blocks[ip + 1 + i._arg1]);
                terminal = true;
                break;
            }
            case _OP_NEWOBJ: {
                if(i._arg3 == NOT_ARRAY) {
                    auto aidx = helper_call((uintptr_t)&arena_alloc_arr, word, {arena_p});
                    guard(LLVMBuildICmp(b, LLVMIntNE, aidx, integer(0), "arr_ok"));
                    store(i._arg0, aidx);
                } else {
                    auto tidx = helper_call((uintptr_t)&arena_alloc_tbl, word, {arena_p});
                    guard(LLVMBuildICmp(b, LLVMIntNE, tidx, integer(0), "tbl_ok"));
                    store(i._arg0, tidx);
                }
                break;
            }
            case _OP_GETK: {
                auto recv = st[i._arg2];
                const auto &key = up->_literals[i._arg1];
                if(recv.kind == AK_ROOT) {
                    store(i._arg0, integer(0)); // compile-time AK_FUNC_REF
                } else if(recv.kind == AK_OBJ) {
                    SQString *ks = _string(key);
                    auto obj_idx = load(i._arg2);
                    // Check if all classes in mask share same field_idx.
                    SQInteger common_fidx = -2;
                    for(size_t k = 0; k < classes.size(); ++k) {
                        if(!(recv.mask & (1u << k))) continue;
                        SQInteger fi = classes[k].field_map[ks];
                        if(common_fidx == -2) common_fidx = fi;
                        else if(common_fidx != fi) common_fidx = -1;
                    }
                    if(common_fidx >= 0) {
                        store(i._arg0, LLVMBuildLoad2(b, word, field_ptr(obj_idx, common_fidx), "fval"));
                    } else {
                        guard(LLVMBuildICmp(b, LLVMIntNE, obj_idx, integer(0), "obj_nn"));
                        auto omp = byte_gep(b, arena_p, offsetof(SQJitObjArena, obj_mem), "omp");
                        auto obj_mem = LLVMBuildLoad2(b, pointer, omp, "om");
                        auto base_off = LLVMBuildMul(b, obj_idx, integer(stride), "oo");
                        auto kid_v = LLVMBuildLoad2(b, word, LLVMBuildGEP2(b, word, obj_mem, &base_off, 1, "kp"), "kv");
                        auto done_bb = LLVMAppendBasicBlockInContext(c, fn, "fg_done");
                        unsigned nc = 0;
                        for(size_t k = 0; k < classes.size(); ++k) if(recv.mask & (1u << k)) ++nc;
                        auto sw = LLVMBuildSwitch(b, kid_v, fail_bb, nc);
                        for(size_t k = 0; k < classes.size(); ++k) {
                            if(!(recv.mask & (1u << k))) continue;
                            auto cbb = LLVMAppendBasicBlockInContext(c, fn, "fg_k");
                            LLVMAddCase(sw, integer((SQInteger)k), cbb);
                            LLVMPositionBuilderAtEnd(b, cbb);
                            auto foff = LLVMBuildAdd(b, base_off, integer(1 + classes[k].field_map[ks]), "fo");
                            store(i._arg0, LLVMBuildLoad2(b, word, LLVMBuildGEP2(b, word, obj_mem, &foff, 1, "fp"), "fv"));
                            LLVMBuildBr(b, done_bb);
                        }
                        LLVMPositionBuilderAtEnd(b, done_bb);
                    }
                } else if(recv.kind == AK_ARR) {
                    auto arr_p = arr_struct_ptr(load(i._arg2));
                    auto len = LLVMBuildLoad2(b, word, byte_gep(b, arr_p, offsetof(SQJitArenaArr, len), "lp"), "len");
                    auto idx = integer(_integer(key));
                    guard(LLVMBuildICmp(b, LLVMIntULT, idx, len, "ib"));
                    auto data = LLVMBuildLoad2(b, pointer, byte_gep(b, arr_p, offsetof(SQJitArenaArr, data), "dp"), "data");
                    store(i._arg0, LLVMBuildLoad2(b, word, LLVMBuildGEP2(b, word, data, &idx, 1, "ep"), "ev"));
                }
                break;
            }
            case _OP_GET: {
                auto recv = st[i._arg1];
                if(recv.kind == AK_ROOT) {
                    store(i._arg0, integer(0));
                } else if(recv.kind == AK_OBJ) {
                    SQString *ks = st[i._arg2].str_lit;
                    auto obj_idx = load(i._arg1);
                    SQInteger common_fidx = -2;
                    for(size_t k = 0; k < classes.size(); ++k) {
                        if(!(recv.mask & (1u << k))) continue;
                        SQInteger fi = classes[k].field_map[ks];
                        if(common_fidx == -2) common_fidx = fi;
                        else if(common_fidx != fi) common_fidx = -1;
                    }
                    if(common_fidx >= 0) {
                        store(i._arg0, LLVMBuildLoad2(b, word, field_ptr(obj_idx, common_fidx), "fval"));
                    } else {
                        guard(LLVMBuildICmp(b, LLVMIntNE, obj_idx, integer(0), "obj_nn"));
                        auto omp = byte_gep(b, arena_p, offsetof(SQJitObjArena, obj_mem), "omp");
                        auto obj_mem = LLVMBuildLoad2(b, pointer, omp, "om");
                        auto base_off = LLVMBuildMul(b, obj_idx, integer(stride), "oo");
                        auto kid_v = LLVMBuildLoad2(b, word, LLVMBuildGEP2(b, word, obj_mem, &base_off, 1, "kp"), "kv");
                        auto done_bb = LLVMAppendBasicBlockInContext(c, fn, "fg_done");
                        unsigned nc = 0;
                        for(size_t k = 0; k < classes.size(); ++k) if(recv.mask & (1u << k)) ++nc;
                        auto sw = LLVMBuildSwitch(b, kid_v, fail_bb, nc);
                        for(size_t k = 0; k < classes.size(); ++k) {
                            if(!(recv.mask & (1u << k))) continue;
                            auto cbb = LLVMAppendBasicBlockInContext(c, fn, "fg_k");
                            LLVMAddCase(sw, integer((SQInteger)k), cbb);
                            LLVMPositionBuilderAtEnd(b, cbb);
                            auto foff = LLVMBuildAdd(b, base_off, integer(1 + classes[k].field_map[ks]), "fo");
                            store(i._arg0, LLVMBuildLoad2(b, word, LLVMBuildGEP2(b, word, obj_mem, &foff, 1, "fp"), "fv"));
                            LLVMBuildBr(b, done_bb);
                        }
                        LLVMPositionBuilderAtEnd(b, done_bb);
                    }
                } else if(recv.kind == AK_ARR) {
                    auto arr_p = arr_struct_ptr(load(i._arg1));
                    auto len = LLVMBuildLoad2(b, word, byte_gep(b, arr_p, offsetof(SQJitArenaArr, len), "lp"), "len");
                    auto idx = load(i._arg2);
                    guard(LLVMBuildICmp(b, LLVMIntULT, idx, len, "ib"));
                    auto data = LLVMBuildLoad2(b, pointer, byte_gep(b, arr_p, offsetof(SQJitArenaArr, data), "dp"), "data");
                    store(i._arg0, LLVMBuildLoad2(b, word, LLVMBuildGEP2(b, word, data, &idx, 1, "ep"), "ev"));
                } else if(recv.kind == AK_TBL) {
                    auto tidx = load(i._arg1);
                    guard(LLVMBuildICmp(b, LLVMIntNE, tidx, integer(0), "tbl_nn"));
                    auto ok = helper_call((uintptr_t)&arena_tbl_get, word, {arena_p, tidx, load(i._arg2), tmp_out});
                    guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "tg_ok"));
                    store(i._arg0, LLVMBuildLoad2(b, word, tmp_out, "tv"));
                }
                break;
            }
            case _OP_SET: {
                auto recv = st[i._arg1];
                auto val = load(i._arg3);
                if(recv.kind == AK_OBJ) {
                    SQString *ks = st[i._arg2].str_lit;
                    auto obj_idx = load(i._arg1);
                    SQInteger common_fidx = -2;
                    for(size_t k = 0; k < classes.size(); ++k) {
                        if(!(recv.mask & (1u << k))) continue;
                        SQInteger fi = classes[k].field_map[ks];
                        if(common_fidx == -2) common_fidx = fi;
                        else if(common_fidx != fi) common_fidx = -1;
                    }
                    if(common_fidx >= 0) {
                        LLVMBuildStore(b, val, field_ptr(obj_idx, common_fidx));
                    } else {
                        guard(LLVMBuildICmp(b, LLVMIntNE, obj_idx, integer(0), "obj_nn"));
                        auto omp = byte_gep(b, arena_p, offsetof(SQJitObjArena, obj_mem), "omp");
                        auto obj_mem = LLVMBuildLoad2(b, pointer, omp, "om");
                        auto base_off = LLVMBuildMul(b, obj_idx, integer(stride), "oo");
                        auto kid_v = LLVMBuildLoad2(b, word, LLVMBuildGEP2(b, word, obj_mem, &base_off, 1, "kp"), "kv");
                        auto done_bb = LLVMAppendBasicBlockInContext(c, fn, "fs_done");
                        unsigned nc = 0;
                        for(size_t k = 0; k < classes.size(); ++k) if(recv.mask & (1u << k)) ++nc;
                        auto sw = LLVMBuildSwitch(b, kid_v, fail_bb, nc);
                        for(size_t k = 0; k < classes.size(); ++k) {
                            if(!(recv.mask & (1u << k))) continue;
                            auto cbb = LLVMAppendBasicBlockInContext(c, fn, "fs_k");
                            LLVMAddCase(sw, integer((SQInteger)k), cbb);
                            LLVMPositionBuilderAtEnd(b, cbb);
                            auto foff = LLVMBuildAdd(b, base_off, integer(1 + classes[k].field_map[ks]), "fo");
                            LLVMBuildStore(b, val, LLVMBuildGEP2(b, word, obj_mem, &foff, 1, "fp"));
                            LLVMBuildBr(b, done_bb);
                        }
                        LLVMPositionBuilderAtEnd(b, done_bb);
                    }
                } else if(recv.kind == AK_ARR) {
                    auto arr_p = arr_struct_ptr(load(i._arg1));
                    auto len = LLVMBuildLoad2(b, word, byte_gep(b, arr_p, offsetof(SQJitArenaArr, len), "lp"), "len");
                    auto idx = load(i._arg2);
                    guard(LLVMBuildICmp(b, LLVMIntULT, idx, len, "ib"));
                    auto data = LLVMBuildLoad2(b, pointer, byte_gep(b, arr_p, offsetof(SQJitArenaArr, data), "dp"), "data");
                    LLVMBuildStore(b, val, LLVMBuildGEP2(b, word, data, &idx, 1, "ep"));
                } else if(recv.kind == AK_TBL) {
                    auto tidx = load(i._arg1);
                    guard(LLVMBuildICmp(b, LLVMIntNE, tidx, integer(0), "tbl_nn"));
                    auto ok = helper_call((uintptr_t)&arena_tbl_set, word, {arena_p, tidx, load(i._arg2), val});
                    guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "ts_ok"));
                }
                if(i._arg0 != 255) store(i._arg0, val);
                break;
            }
            case _OP_NEWSLOT: {
                auto tidx = load(i._arg1);
                auto val = load(i._arg3);
                guard(LLVMBuildICmp(b, LLVMIntNE, tidx, integer(0), "tbl_nn"));
                auto ok = helper_call((uintptr_t)&arena_tbl_newslot, word, {arena_p, tidx, load(i._arg2), val});
                guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "tns_ok"));
                if(i._arg0 != 255) store(i._arg0, val);
                break;
            }
            case _OP_EXISTS: {
                auto tidx = load(i._arg1);
                guard(LLVMBuildICmp(b, LLVMIntNE, tidx, integer(0), "tbl_nn"));
                auto ex = helper_call((uintptr_t)&arena_tbl_exists, word, {arena_p, tidx, load(i._arg2)});
                store(i._arg0, ex);
                break;
            }
            case _OP_DELETE: {
                auto tidx = load(i._arg1);
                guard(LLVMBuildICmp(b, LLVMIntNE, tidx, integer(0), "tbl_nn"));
                auto ok = helper_call((uintptr_t)&arena_tbl_del, word, {arena_p, tidx, load(i._arg2), tmp_out});
                guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "td_ok"));
                store(i._arg0, LLVMBuildLoad2(b, word, tmp_out, "dv"));
                break;
            }
            case _OP_PREPCALL:
            case _OP_PREPCALLK: {
                auto recv_val = load(i._arg2);
                store(i._arg0, integer(0));
                store(i._arg3, recv_val);
                break;
            }
            case _OP_CALL:
            case _OP_TAILCALL: {
                auto fn_t = st[i._arg1];
                LLVMValueRef call_res = integer(0);
                auto next_depth = LLVMBuildAdd(b, depth_v, integer(1), "nd");
                if(fn_t.kind == AK_PREP_CTOR) {
                    SQInteger kid = fn_t.ref_id;
                    // Inline fast-path object allocation from arena!
                    auto len_p = byte_gep(b, arena_p, offsetof(SQJitObjArena, obj_len), "olp");
                    auto cap_p = byte_gep(b, arena_p, offsetof(SQJitObjArena, obj_cap), "ocp");
                    auto olen = LLVMBuildLoad2(b, word, len_p, "olen");
                    auto ocap = LLVMBuildLoad2(b, word, cap_p, "ocap");
                    auto grow_bb = LLVMAppendBasicBlockInContext(c, fn, "ogrow");
                    auto alloc_bb = LLVMAppendBasicBlockInContext(c, fn, "oalloc");
                    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntSLT, olen, ocap, "oroom"), alloc_bb, grow_bb);

                    LLVMPositionBuilderAtEnd(b, grow_bb);
                    auto gok = helper_call((uintptr_t)&arena_grow_obj, word, {arena_p});
                    guard(LLVMBuildICmp(b, LLVMIntNE, gok, integer(0), "gok"));
                    LLVMBuildBr(b, alloc_bb);

                    LLVMPositionBuilderAtEnd(b, alloc_bb);
                    auto obj_idx = LLVMBuildLoad2(b, word, len_p, "oidx");
                    LLVMBuildStore(b, LLVMBuildAdd(b, obj_idx, integer(1), "nlen"), len_p);
                    auto obj_mem = LLVMBuildLoad2(b, pointer, byte_gep(b, arena_p, offsetof(SQJitObjArena, obj_mem), "omp"), "om");
                    auto base_off = LLVMBuildMul(b, obj_idx, integer(stride), "oo");
                    LLVMBuildStore(b, integer(kid), LLVMBuildGEP2(b, word, obj_mem, &base_off, 1, "kp"));
                    const auto &cb = classes[kid].binding;
                    for(size_t f = 0; f < cb.defaults.size(); ++f) {
                        SQInteger dbits = 0;
                        if(sq_type(cb.defaults[f]) == OT_BOOL) dbits = _integer(cb.defaults[f]) ? 1 : 0;
                        else if(sq_type(cb.defaults[f]) != OT_NULL) std::memcpy(&dbits, &cb.defaults[f]._unVal, sizeof(dbits));
                        auto foff = LLVMBuildAdd(b, base_off, integer(1 + (SQInteger)f), "fo");
                        LLVMBuildStore(b, integer(dbits), LLVMBuildGEP2(b, word, obj_mem, &foff, 1, "fp"));
                    }
                    if(classes[kid].ctor_unit >= 0) {
                        SQInteger cuid = classes[kid].ctor_unit;
                        std::vector<LLVMValueRef> cargs = {arena_p, fail_p, next_depth, obj_idx};
                        for(SQInteger a = 1; a < i._arg3; ++a) cargs.push_back(load(i._arg2 + a));
                        LLVMBuildCall2(b, units[cuid].fn_type, units[cuid].fn, cargs.data(), (unsigned)cargs.size(), "");
                        check_failed();
                    }
                    call_res = obj_idx;
                } else if(fn_t.kind == AK_PREP_METHOD) {
                    uint32_t m = fn_t.mask;
                    std::vector<LLVMValueRef> cargs = {arena_p, fail_p, next_depth};
                    for(SQInteger a = 0; a < i._arg3; ++a) cargs.push_back(load(i._arg2 + a));
                    if((m & (m - 1)) == 0) {
                        SQInteger kid = __builtin_ctz(m);
                        SQInteger muid = classes[kid].method_unit[fn_t.str_lit];
                        call_res = LLVMBuildCall2(b, units[muid].fn_type, units[muid].fn, cargs.data(), (unsigned)cargs.size(), "mc");
                    } else {
                        auto disp = get_or_build_dispatcher(m, fn_t.str_lit, i._arg3);
                        call_res = LLVMBuildCall2(b, disp.second, disp.first, cargs.data(), (unsigned)cargs.size(), "dc");
                    }
                    check_failed();
                } else if(fn_t.kind == AK_PREP_FREE) {
                    SQInteger fuid = fn_t.ref_id;
                    std::vector<LLVMValueRef> cargs = {arena_p, fail_p, next_depth, integer(0)};
                    for(SQInteger a = 1; a < i._arg3; ++a) cargs.push_back(load(i._arg2 + a));
                    call_res = LLVMBuildCall2(b, units[fuid].fn_type, units[fuid].fn, cargs.data(), (unsigned)cargs.size(), "fc");
                    check_failed();
                } else if(fn_t.kind == AK_PREP_ARR) {
                    auto arr_idx = load(i._arg2);
                    if(fn_t.ref_id == 0) { // append
                        auto ok = helper_call((uintptr_t)&arena_arr_append, word, {arena_p, arr_idx, load(i._arg2 + 1)});
                        guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "app_ok"));
                        call_res = arr_idx;
                    } else if(fn_t.ref_id == 1) { // len
                        auto arr_p = arr_struct_ptr(arr_idx);
                        call_res = LLVMBuildLoad2(b, word, byte_gep(b, arr_p, offsetof(SQJitArenaArr, len), "lp"), "len");
                    } else if(fn_t.ref_id == 2) { // sort
                        SQInteger cmp_uid = st[i._arg2 + 1].ref_id;
                        auto sh = get_or_build_sort(cmp_uid);
                        LLVMValueRef sargs[] = {arena_p, fail_p, next_depth, arr_idx};
                        call_res = LLVMBuildCall2(b, sh.second, sh.first, sargs, 4, "sc");
                        check_failed();
                    }
                } else if(fn_t.kind == AK_PREP_NUM) {
                    auto v = load(i._arg2);
                    auto rk = st[i._arg2].kind;
                    if(fn_t.ref_id == 0) { // tofloat
                        call_res = (rk == AK_FLOAT) ? v : LLVMBuildBitCast(b, LLVMBuildSIToFP(b, v, real, "tf"), word, "tfb");
                    } else { // tointeger
                        call_res = v;
                        if(rk == AK_FLOAT) {
                            auto fv = LLVMBuildBitCast(b, v, real, "fv");
                            // fptosi produces poison for NaNs and out-of-range inputs.
                            guard(LLVMBuildFCmp(b, LLVMRealOGE, fv, LLVMConstReal(real, -9223372036854775808.0), "ti_low"));
                            guard(LLVMBuildFCmp(b, LLVMRealOLT, fv, LLVMConstReal(real, 9223372036854775808.0), "ti_high"));
                            call_res = LLVMBuildFPToSI(b, fv, word, "ti");
                        }
                    }
                }
                if(i.op == _OP_TAILCALL) {
                    LLVMBuildRet(b, call_res);
                    terminal = true;
                } else if(i._arg0 != 255) {
                    store(i._arg0, call_res);
                }
                break;
            }
            case _OP_RETURN: {
                if(i._arg0 == 255) LLVMBuildRet(b, integer(0));
                else LLVMBuildRet(b, load(i._arg1));
                terminal = true;
                break;
            }
            default:
                return false;
            }
            if(!terminal) LLVMBuildBr(b, blocks[ip + 1]);
        }
    }

    // Build top-level native entry wrapper: SQInteger entry(SQObjectPtr *stack, SQObjectPtr *out, SQClosure *closure)
    LLVMTypeRef wrapper_params[] = {pointer, pointer, pointer};
    auto wrapper_ty = LLVMFunctionType(word, wrapper_params, 3, false);
    std::string body_name = uses_float ? entry_name + "_body" : entry_name;
    auto entry_fn = LLVMAddFunction(ir.module, body_name.c_str(), wrapper_ty);
    if(uses_float) LLVMSetLinkage(entry_fn, LLVMInternalLinkage);

    auto w_entry = LLVMAppendBasicBlockInContext(c, entry_fn, "entry");
    auto w_fail = LLVMAppendBasicBlockInContext(c, entry_fn, "guard_fail");
    LLVMPositionBuilderAtEnd(b, w_fail);
    LLVMBuildRet(b, integer(SQ_JIT_NATIVE_GUARD_FAILED));

    LLVMPositionBuilderAtEnd(b, w_entry);
    auto w_guard = [&](LLVMValueRef cond) {
        auto next = LLVMAppendBasicBlockInContext(c, entry_fn, "ok");
        LLVMBuildCondBr(b, cond, next, w_fail);
        LLVMPositionBuilderAtEnd(b, next);
    };
    auto w_helper = [&](uintptr_t addr, LLVMTypeRef ret_ty, const std::vector<LLVMValueRef> &args) {
        std::vector<LLVMTypeRef> tys;
        for(auto a : args) tys.push_back(LLVMTypeOf(a));
        auto fty = LLVMFunctionType(ret_ty, tys.data(), (unsigned)tys.size(), false);
        return LLVMBuildCall2(b, fty, ptr_const(addr), const_cast<LLVMValueRef *>(args.data()),
                              (unsigned)args.size(), ret_ty == void_ty ? "" : "wh");
    };

    // Runtime guards (zero mutations before these pass!).
    w_guard(LLVMBuildICmp(b, LLVMIntNE,
        w_helper((uintptr_t)&class_bindings_match, word, {ptr_const((uintptr_t)artifact.get()), LLVMGetParam(entry_fn, 0), LLVMGetParam(entry_fn, 2)}),
        integer(0), "cls_ok"));
    if(!artifact->bindings.empty()) {
        w_guard(LLVMBuildICmp(b, LLVMIntNE,
            w_helper((uintptr_t)&bindings_match, word, {ptr_const((uintptr_t)artifact.get()), LLVMGetParam(entry_fn, 0), LLVMGetParam(entry_fn, 2)}),
            integer(0), "fn_ok"));
    }
    if(!artifact->numeric_bindings.empty()) {
        w_guard(LLVMBuildICmp(b, LLVMIntNE,
            w_helper((uintptr_t)&numeric_bindings_match, word, {ptr_const((uintptr_t)artifact.get()), LLVMGetParam(entry_fn, 0), LLVMGetParam(entry_fn, 2)}),
            integer(0), "num_ok"));
    }
    if(arr_del_flags) {
        w_guard(LLVMBuildICmp(b, LLVMIntNE,
            w_helper((uintptr_t)&arena_delegates_match, word, {ptr_const((uintptr_t)p->_sharedstate), integer(arr_del_flags)}),
            integer(0), "del_ok"));
    }

    // Validate & load scalar entry arguments.
    auto tag_ty = LLVMIntTypeInContext(c, sizeof(SQObjectType) * 8);
    std::vector<LLVMValueRef> root_call_args;
    auto arena_ty = LLVMArrayType2(byte, sizeof(SQJitObjArena));
    auto arena_alloca = LLVMBuildAlloca(b, arena_ty, "arena");
    LLVMSetAlignment(arena_alloca, alignof(SQJitObjArena));
    auto fail_alloca = LLVMBuildAlloca(b, byte, "fail_flag");
    LLVMBuildStore(b, LLVMConstInt(byte, 0, false), fail_alloca);

    std::vector<LLVMValueRef> arg_vals;
    for(SQInteger a = 1; a < p->_nparameters; ++a) {
        SQInteger base_off = a * (SQInteger)sizeof(SQObjectPtr);
        auto tptr = byte_gep(b, LLVMGetParam(entry_fn, 0), base_off + (SQInteger)offsetof(SQObject, _type), "tp");
        auto vptr = byte_gep(b, LLVMGetParam(entry_fn, 0), base_off + (SQInteger)offsetof(SQObject, _unVal), "vp");
        auto tag = LLVMBuildLoad2(b, tag_ty, tptr, "tag");
        SQObjectType want = root_args[a].kind == AK_INT ? OT_INTEGER : root_args[a].kind == AK_FLOAT ? OT_FLOAT : OT_BOOL;
        w_guard(LLVMBuildICmp(b, LLVMIntEQ, tag, LLVMConstInt(tag_ty, want, false), "arg_ok"));
        arg_vals.push_back(LLVMBuildLoad2(b, word, vptr, "arg"));
    }

    w_helper((uintptr_t)&arena_init, void_ty, {arena_alloca, integer(stride)});
    root_call_args = {arena_alloca, fail_alloca, integer(0), integer(0)};
    for(auto av : arg_vals) root_call_args.push_back(av);
    auto res_val = LLVMBuildCall2(b, units[0].fn_type, units[0].fn, root_call_args.data(), (unsigned)root_call_args.size(), "res");
    w_helper((uintptr_t)&arena_destroy, void_ty, {arena_alloca});
    w_guard(LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildLoad2(b, byte, fail_alloca, "ff"), LLVMConstInt(byte, 0, false), "ran_ok"));

    SQJitSlotKind pub_kind = root_ret == AK_FLOAT ? SQ_JIT_SLOT_FLOAT : root_ret == AK_BOOL ? SQ_JIT_SLOT_BOOL : SQ_JIT_SLOT_INT;
    LLVMValueRef pub = w_helper((uintptr_t)&publish, word, {
        LLVMGetParam(entry_fn, 1), res_val, integer(pub_kind),
        ptr_const((uintptr_t)&sqjit_context(p->_sharedstate)), integer(0)
    });
    LLVMBuildRet(b, pub);

    if(uses_float) {
        auto wrapper = LLVMAddFunction(ir.module, entry_name.c_str(), wrapper_ty);
        auto wb = LLVMAppendBasicBlockInContext(c, wrapper, "floating_entry");
        LLVMPositionBuilderAtEnd(b, wb);
        LLVMTypeRef rftys[] = {pointer, pointer, pointer, pointer};
        auto rfty = LLVMFunctionType(word, rftys, 4, false);
        LLVMValueRef rfargs[] = {entry_fn, LLVMGetParam(wrapper, 0), LLVMGetParam(wrapper, 1), LLVMGetParam(wrapper, 2)};
        LLVMBuildRet(b, LLVMBuildCall2(b, rfty, ptr_const((uintptr_t)&run_floating), rfargs, 4, "rf"));
    }

    char *error = nullptr;
    if(LLVMVerifyModule(ir.module, LLVMReturnStatusAction, &error)) {
        std::string msg = error ? error : "LLVM arena OO IR verification failed";
        LLVMDisposeMessage(error);
        return attempt.Reject(-1, SQ_JIT_REJECT_RESOURCE, msg.c_str());
    }
    LLVMDisposeMessage(error);
    if(uses_float) checked(sqjit_llvm_fold_float_chains(ir.module));
    checked(artifact->shared_jit->run_o2_passes(ir.module));
    auto module = LLVMOrcCreateNewThreadSafeModule(ir.module, ir.thread);
    ir.module = nullptr;
    LLVMOrcExecutorAddress code = 0;
    {
        std::lock_guard<std::mutex> lock(artifact->shared_jit->mutex);
        artifact->rt = LLVMOrcJITDylibCreateResourceTracker(LLVMOrcLLJITGetMainJITDylib(jit));
        checked(sqgi_llvm::add_module_with_rt(jit, artifact->rt, module, artifact->shared_jit->get_target_machine_locked()));
        checked(LLVMOrcLLJITLookup(jit, &code, entry_name.c_str()));
    }
    native->_code.SetExternal((void *)(uintptr_t)code, artifact.release(), Artifact::release);
    native->_stack_live_slots = p->_nparameters;
    native->_stack_storage_slots = p->_nparameters;
    return true;
}
