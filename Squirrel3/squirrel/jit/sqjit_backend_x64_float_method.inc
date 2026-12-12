// A guarded, call-free method keeps numeric intermediates in the native
// frame. Field stores remain in bytecode order so later loads see them.
namespace {
constexpr SQInt32 float_method_untouched = -1;
constexpr SQInt32 float_method_number = -2;

// All field and frame guards have passed. An empty site can acquire the
// receiver class early because stack[0] pins it throughout this call-free
// method. Eviction of a different class can run a release hook at GETK.
SQInteger prepare_float_getters(SQObjectPtr *stack, SQFunctionProto *proto)
{
    SQClass *klass = _instance(stack[0])->_class;
    for(SQInteger ip = 0; ip < proto->_ninstructions; ++ip) {
        if(proto->_instructions[ip].op != _OP_GETK) continue;
        const SQObjectPtr &owner = proto->MemberCacheAt(ip)->_owner;
        if(sq_type(owner) == OT_NULL || (sq_type(owner) == OT_CLASS && _class(owner) == klass))
            continue;
        // Multiple getter sites can collectively hold the last references.
        SQUnsignedInteger drops = 0;
        for(SQUnsignedInteger n = 0; n < proto->_membercache.size(); ++n) {
            const SQObjectPtr &other = proto->_membercache[n]._owner;
            if(sq_type(other) == sq_type(owner) && _rawval(other) == _rawval(owner)) ++drops;
        }
        if(!SQJitWriteLog::CanReleaseInContext(*proto->_sharedstate->_jit_context, owner, drops))
            return 0;
    }
    // Check every eviction before acquiring even the first cache reference.
    SQObjectPtr value;
    for(SQInteger ip = 0; ip < proto->_ninstructions; ++ip) {
        const SQInstruction &i = proto->_instructions[ip];
        if(i.op == _OP_GETK)
            sq_member_cache_fill(proto->MemberCacheAt(ip), stack[0], proto->_literals[i._arg1], value);
    }
    return 1;
}

// A positive result is the number of slots live in the caller. Zero lets a
// foreign raw frame use the ordinary native entry. Negative requires VM replay.
SQInteger float_method_frame(SQObjectPtr *stack, SQFunctionProto *proto, SQClosure *closure)
{
    SQJitContext &ctx = *proto->_sharedstate->_jit_context;
    SQVM *vm = ctx.active_vm;
    SQJitCallWindow window{};
    const bool vm_frame = SQJitCallWindow::Locate(vm, stack, window);
    if(vm_frame && (!vm->ci || !window.Fits(proto->_stacksize, proto->_nparameters))) return -1;
    if(closure && closure->_env && (sq_type(stack[0]) != sq_type(closure->_env->_obj) ||
        _rawval(stack[0]) != _rawval(closure->_env->_obj))) return -1;
    if(!vm_frame) return 0;
    const SQInteger live = std::min(proto->_stacksize, window.live);
    if(ctx.active_logs || (vm->_openouters && vm->_openouters->_valptr >= stack) ||
        sq_type(stack[0]) != OT_INSTANCE) return -1;
    auto safe = [&](const SQObjectPtr &v) {
        return !ISREFCOUNTED(sq_type(v)) || sq_type(v) == OT_STRING ||
            (sq_type(v) == OT_INSTANCE && _instance(v) == _instance(stack[0]));
    };
    if(!safe(vm->temp_reg)) return -1;
    for(SQInteger n = proto->_nparameters; n < live; ++n) if(!safe(stack[n])) return -1;
    for(SQInteger n = live; n < proto->_stacksize; ++n)
        if(ISREFCOUNTED(sq_type(stack[n]))) return -1;
    return live;
}

// The emitter appends signed 32-bit words to the artifact. Read with memcpy
// because instruction bytes have no alignment guarantee. Native local slots
// grow down from local zero and each occupies one SQInteger.
void finish_float_method(SQObjectPtr *stack, SQFunctionProto *proto, SQObjectPtr *out,
    const unsigned char *locals, const unsigned char *plan)
{
    auto next_word = [&]() {
        SQInt32 value;
        memcpy(&value, plan, sizeof(value));
        plan += sizeof(value);
        return value;
    };
    auto get_float = [&](SQInteger reg) {
        SQFloat value;
        memcpy(&value, locals - reg * sizeof(SQInteger), sizeof(value));
        return value;
    };
    const SQInteger live_slot = next_word(), temp_dst = next_word(), temp_kind = next_word();
    SQInteger live;
    memcpy(&live, locals - live_slot * sizeof(SQInteger), sizeof(live));
    // GET swaps the old destination into the VM temporary. Read an entry
    // value before publishing any overwritten register.
    if(temp_dst >= 0) {
        SQObjectPtr &temp = proto->_sharedstate->_jit_context->active_vm->temp_reg;
        if(temp_kind == float_method_untouched) temp = stack[temp_dst];
        else if(temp_kind == float_method_number) temp = get_float(live_slot + 1);
        else temp = proto->_literals[temp_kind];
    }
    for(SQInteger n = proto->_nparameters; n < live; ++n) {
        const SQInt32 kind = next_word();
        if(kind == float_method_number) stack[n] = get_float(n);
        else if(kind >= 0) stack[n] = proto->_literals[kind];
    }
    // Entry excluded reference owners above top and the body never boxes there.
    for(SQInteger n = live; n < proto->_stacksize; ++n) {
        stack[n]._type = OT_NULL;
        stack[n]._unVal.raw = 0;
    }
    const SQInstruction &ret = proto->_instructions[proto->_ninstructions-1];
    if(ret._arg0 == 0xff) out->Null();
    else *out = get_float(ret._arg1);
}

bool emit_float_method(SQJitNativeCodeBuffer &buf, SQFunctionProto *proto, SQObjectPtr *entry,
    std::vector<SQObjectPtr> &dependencies, SQInteger closure_slot, SQInteger live_slot, bool &accepted)
{
    if(sq_type(entry[0]) != OT_INSTANCE) return true;
    for(SQInteger n = 1; n < proto->_nparameters; ++n)
        if(sq_type(entry[n]) != OT_FLOAT) return true;
    SQInstance *instance = _instance(entry[0]);
    if(!instance->_class->_locked || proto->_ninstructions > 64 ||
        proto->_instructions[proto->_ninstructions-1].op != _OP_RETURN) return true;
    // Nonnegative values identify string literals. Scratch starts untyped.
    const SQInteger number = float_method_number;
    std::vector<SQInteger> kinds(proto->_stacksize, -1);
    for(SQInteger n = 1; n < proto->_nparameters; ++n) kinds[n] = number;
    auto load_kind = [&](SQInteger reg, SQInteger lit) {
        if(lit < 0 || lit >= proto->_nliterals || reg < proto->_nparameters) return false;
        SQObjectType t = sq_type(proto->_literals[lit]);
        if(t != OT_STRING && t != OT_FLOAT) return false;
        kinds[reg] = t == OT_FLOAT ? number : lit;
        return true;
    };
    std::vector<SQInteger> field_at(proto->_ninstructions, -1);
    SQInteger last_get = -1, temp_kind = float_method_untouched;
    std::vector<SQInteger> fields;
    for(SQInteger ip = 0; ip < proto->_ninstructions; ++ip) {
        const SQInstruction &i = proto->_instructions[ip];
        SQInteger field = -1;
        if(i.op == _OP_LOAD || i.op == _OP_DLOAD) {
            if(!load_kind(i._arg0, i._arg1) || (i.op == _OP_DLOAD && !load_kind(i._arg2, i._arg3))) return true;
        }
        else if(i.op == _OP_GET || i.op == _OP_GETK || i.op == _OP_SET) {
            const bool store = i.op == _OP_SET;
            if((i.op == _OP_GETK ? i._arg2 : i._arg1) != 0 ||
                (store && kinds[i._arg3] != number)) return true;
            SQInteger lit = i.op == _OP_GETK ? i._arg1 : kinds[i._arg2];
            if(lit < 0 || lit >= proto->_nliterals || sq_type(proto->_literals[lit]) != OT_STRING) return true;
            SQObjectPtr *member = instance->_class->_members->GetRawSlot(proto->_literals[lit]);
            if(!member || !_isfield(*member)) return true;
            field = _member_idx(*member);
            if(sq_type(instance->_values[field]) != OT_FLOAT) return true;
            if(std::find(fields.begin(), fields.end(), field) == fields.end()) fields.push_back(field);
            field_at[ip] = field;
            if(!store) {
                last_get = ip;
                temp_kind = kinds[i._arg0];
            }
            if(!store || i._arg0 != 0xff) {
                if(i._arg0 < proto->_nparameters) return true;
                kinds[i._arg0] = number;
            }
        }
        else if(i.op == _OP_ADD || i.op == _OP_SUB || i.op == _OP_MUL) {
            if(kinds[i._arg1] != number || kinds[i._arg2] != number || i._arg0 < proto->_nparameters) return true;
            kinds[i._arg0] = number;
        }
        else if(i.op == _OP_RETURN && ip == proto->_ninstructions-1 &&
            (i._arg0 == 0xff || kinds[i._arg1] == number)) break;
        else return true;
    }
    if(fields.empty()) return true;
    accepted = true;
    sqjit_context(proto->_sharedstate); // The installed helpers borrow this context throughout its VM lifetime.

    SQWeakRef *witness = sqjit_keep_weak_reference(dependencies, instance->_class->GetWeakRef(OT_CLASS));
    std::vector<SQInteger> misses;
    auto miss = [&]() {
        SQInteger patch;
        if(!sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_NE, &patch)) return false;
        misses.push_back(patch);
        return true;
    };
    SQInteger raw_frame, unsafe_frame;
    if(!sqjit_native_emit_mov_rdi_r13(&buf) || !sqjit_native_emit_mov_rsi_i64(&buf, (SQInteger)(intptr_t)proto) ||
        !sqjit_native_emit_mov_rdx_mem(&buf, closure_slot) ||
        !sqjit_native_emit_mov_rax_ptr(&buf, (const void *)float_method_frame) ||
        !sqjit_native_emit_call_rax(&buf) || !sqjit_native_emit_test_rax_rax(&buf) ||
        !sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_E, &raw_frame) ||
        !sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_L, &unsafe_frame) ||
        !sqjit_native_emit_mov_local_mem_rax(&buf, live_slot)) return false;
    misses.push_back(unsafe_frame);
    // The caller verifies the receiver tag before entering. Keep the instance
    // in RAX while checking each raw field, including fields only written.
    if(!sqjit_native_emit_mov_rax_stack_value(&buf, 0) ||
        !sqjit_native_emit_u8(&buf, 0x48) || !sqjit_native_emit_u8(&buf, 0x8b) ||
        !sqjit_native_emit_u8(&buf, 0x88) || !sqjit_native_emit_i32(&buf, offsetof(SQInstance, _class)) ||
        !sqjit_native_emit_mov_rdx_i64(&buf, (SQInteger)(intptr_t)witness) ||
        !sqjit_native_emit_u8(&buf, 0x48) || !sqjit_native_emit_u8(&buf, 0x39) ||
        !sqjit_native_emit_u8(&buf, 0x91) || !sqjit_native_emit_i32(&buf, offsetof(SQClass, _weakref)) || !miss()) return false;
    for(SQInteger f : fields) {
        const SQInteger offset = offsetof(SQInstance, _values) + f * sizeof(SQObjectPtr) + offsetof(SQObject, _type);
        if(!sqjit_native_emit_u8(&buf, 0x81) || !sqjit_native_emit_u8(&buf, 0xb8) ||
            !sqjit_native_emit_i32(&buf, offset) || !sqjit_native_emit_i32(&buf, OT_FLOAT) || !miss()) return false;
    }
    for(SQInteger n = 1; n < proto->_nparameters; ++n)
        if(!sqjit_native_emit_cmp_stack_type_i32(&buf, n, OT_FLOAT) || !miss()) return false;
    // R15 holds the guarded instance while literal materialization uses RAX.
    if(!sqjit_native_emit_u8(&buf, 0x49) || !sqjit_native_emit_u8(&buf, 0x89) ||
        !sqjit_native_emit_u8(&buf, 0xc7)) return false;
    std::vector<SQInteger> cold_getters;
    for(SQInteger ip = 0; ip < proto->_ninstructions; ++ip) {
        if(proto->_instructions[ip].op != _OP_GETK) continue;
        SQMemberCache *cache = proto->MemberCacheAt(ip);
        if(cold_getters.empty() && !sqjit_native_emit_mov_rdx_i64(&buf,
            (SQInteger)(intptr_t)proto->_membercache._vals)) return false;
        // RCX still holds the guarded class. A field cache for this literal
        // and locked class always names the same field index.
        SQInteger offset = (cache - proto->_membercache._vals) * sizeof(SQMemberCache);
        SQInteger owner_miss, kind_miss;
        if(!sqjit_native_emit_u8(&buf, 0x48) || !sqjit_native_emit_u8(&buf, 0x39) ||
            !sqjit_native_emit_u8(&buf, 0x8a) || !sqjit_native_emit_i32(&buf,
                offset + offsetof(SQMemberCache, _owner) + offsetof(SQObject, _unVal)) ||
            !sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_NE, &owner_miss) ||
            !sqjit_native_emit_u8(&buf, 0x83) || !sqjit_native_emit_u8(&buf, 0xba) ||
            !sqjit_native_emit_i32(&buf, offset + offsetof(SQMemberCache, _kind)) ||
            !sqjit_native_emit_u8(&buf, SQ_MEMBER_CACHE_INSTANCE_FIELD) ||
            !sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_NE, &kind_miss)) return false;
        cold_getters.push_back(owner_miss);
        cold_getters.push_back(kind_miss);
    }
    if(!cold_getters.empty()) {
        SQInteger ready, failed;
        if(!sqjit_native_emit_jmp_placeholder(&buf, &ready)) return false;
        for(SQInteger patch : cold_getters)
            if(!sqjit_native_patch_i32(&buf, patch, buf.size - patch - 4)) return false;
        if(!sqjit_native_emit_mov_rdi_r13(&buf) ||
            !sqjit_native_emit_mov_rsi_i64(&buf, (SQInteger)(intptr_t)proto) ||
            !sqjit_native_emit_mov_rax_ptr(&buf, (const void *)prepare_float_getters) ||
            !sqjit_native_emit_call_rax(&buf) || !sqjit_native_emit_test_rax_rax(&buf) ||
            !sqjit_native_emit_jcc_placeholder(&buf, SQ_JIT_JCC_E, &failed) ||
            !sqjit_native_patch_i32(&buf, ready, buf.size - ready - 4)) return false;
        misses.push_back(failed);
    }
    const bool previous_cache = buf.cache_floats;
    buf.cache_floats = true;
    for(SQInteger n = 1; n < proto->_nparameters; ++n)
        if(!sqjit_native_emit_mov_xmm0_stack_float_value(&buf, n) ||
            !sqjit_native_emit_mov_local_float_xmm0(&buf, n)) return false;
    auto literal = [&](SQInteger dst, SQInteger lit) {
        const SQObjectPtr &value = proto->_literals[lit];
        return sq_type(value) == OT_STRING || sqjit_native_emit_mov_local_float_const(&buf, dst, _float(value));
    };
    auto field_access = [&](SQInteger field, bool store) {
        SQInteger disp = offsetof(SQInstance, _values) + field * sizeof(SQObjectPtr) + offsetof(SQObject, _unVal);
        return sqjit_native_emit_u8(&buf, 0xf2) && sqjit_native_emit_u8(&buf, 0x41) &&
            sqjit_native_emit_u8(&buf, 0x0f) && sqjit_native_emit_u8(&buf, store ? 0x11 : 0x10) &&
            sqjit_native_emit_u8(&buf, 0x87) && sqjit_native_emit_i32(&buf, disp);
    };
    // A local remains an exact copy of a field until either one is written.
    // No calls or side exits occur after this point.
    std::vector<SQInteger> local_field(proto->_stacksize, -1);
    for(SQInteger ip = 0; ip < proto->_ninstructions-1; ++ip) {
        const SQInstruction &i = proto->_instructions[ip];
        if(i.op == _OP_LOAD || i.op == _OP_DLOAD) {
            local_field[i._arg0] = -1;
            if(i.op == _OP_DLOAD) local_field[i._arg2] = -1;
            if(!literal(i._arg0, i._arg1) || (i.op == _OP_DLOAD && !literal(i._arg2, i._arg3))) return false;
        }
        else if(i.op == _OP_GET || i.op == _OP_GETK) {
            if(ip == last_get && temp_kind == number &&
                !sqjit_native_emit_copy_float(&buf, live_slot+1, i._arg0)) return false;
            auto copy = std::find(local_field.begin(), local_field.end(), field_at[ip]);
            if(copy != local_field.end()) {
                if(!sqjit_native_emit_copy_float(&buf, i._arg0, copy - local_field.begin())) return false;
            } else if(!field_access(field_at[ip], false) ||
                !sqjit_native_emit_mov_local_float_xmm0(&buf, i._arg0)) return false;
            local_field[i._arg0] = field_at[ip];
        }
        else if(i.op == _OP_SET) {
            if(!sqjit_native_emit_mov_xmm0_local_float(&buf, i._arg3) || !field_access(field_at[ip], true) ||
                (i._arg0 != 0xff && !sqjit_native_emit_copy_float(&buf, i._arg0, i._arg3))) return false;
            std::replace(local_field.begin(), local_field.end(), field_at[ip], SQInteger(-1));
            local_field[i._arg3] = field_at[ip];
            if(i._arg0 != 0xff) local_field[i._arg0] = field_at[ip];
        }
        else {
            if(!sqjit_native_emit_float_binary(&buf, (SQOpcode)i.op, i._arg0, i._arg2, i._arg1))
                return false;
            local_field[i._arg0] = -1;
        }
    }
    if(!sqjit_native_flush_float_cache(&buf)) return false;
    buf.cache_floats = previous_cache;
    if(!sqjit_native_emit_mov_rdi_r13(&buf) || !sqjit_native_emit_mov_rsi_i64(&buf, (SQInteger)(intptr_t)proto) ||
        !sqjit_native_emit_mov_rdx_r12(&buf) || !sqjit_native_emit_lea_rcx_mem(&buf, 0) ||
        !sqjit_native_emit_u8(&buf, 0x4c) || !sqjit_native_emit_u8(&buf, 0x8d) ||
        !sqjit_native_emit_u8(&buf, 0x05)) return false; // lea r8,[rip+plan]
    const SQInteger plan_patch = buf.size;
    if(!sqjit_native_emit_i32(&buf, 0) ||
        !sqjit_native_emit_mov_rax_ptr(&buf, (const void *)finish_float_method) ||
        !sqjit_native_emit_call_rax(&buf) || !sqjit_native_emit_mov_eax_i32(&buf, SQ_JIT_NATIVE_RETURNED)) return false;
    SQInteger done;
    if(!sqjit_native_emit_jmp_placeholder(&buf, &done)) return false;
    for(SQInteger patch : misses)
        if(!sqjit_native_patch_i32(&buf, patch, buf.size - patch - 4)) return false;
    if(!sqjit_native_emit_mov_eax_i32(&buf, SQ_JIT_NATIVE_GUARD_FAILED) ||
        !sqjit_native_patch_i32(&buf, done, buf.size - done - 4) ||
        !sqjit_native_emit_mov_rsp_rbp(&buf) || !sqjit_native_emit_pop_r15(&buf) ||
        !sqjit_native_emit_pop_r14(&buf) || !sqjit_native_emit_pop_rbx(&buf) || !emit_baseline_return(buf)) return false;
    if(!sqjit_native_patch_i32(&buf, plan_patch, buf.size - plan_patch - 4) ||
        !sqjit_native_emit_i32(&buf, live_slot) ||
        !sqjit_native_emit_i32(&buf, last_get < 0 ? -1 : proto->_instructions[last_get]._arg0) ||
        !sqjit_native_emit_i32(&buf, temp_kind)) return false;
    for(SQInteger n = proto->_nparameters; n < proto->_stacksize; ++n)
        if(!sqjit_native_emit_i32(&buf, kinds[n])) return false;
    return sqjit_native_patch_i32(&buf, raw_frame, buf.size - raw_frame - 4);
}
} // namespace
