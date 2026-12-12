// A method which computes numeric arguments and returns one new instance.
// Guard the observed forward path, emit its floating-point operations, then
// materialize the result with the same initializer used by class calls.
namespace {
struct NumericFactory : ClassLookup {
    struct Field {
        SQInteger param, index;
        SQObjectType tag;
        SQInteger integer;
        SQMemberCache *cache;
    };
    struct Parameter { SQObjectType tag; SQObjectPtr klass; };
    SQFunctionProto *owner = nullptr;
    std::vector<Parameter> params;
    std::vector<Field> fields;
    std::vector<SQInteger> written;
    std::vector<std::pair<SQInteger, SQObjectPtr>> constants;
    Initializer init;
    SQObjectPtr constructor;
    SQInteger base = -1, count = -1, result = -1;
    SQMemberCache *lookup_cache = nullptr, *conversion_cache = nullptr;
    SQObjectPtr conversion, method;
    SQInteger method_index = -1;
    SQMemberCache *method_cache = nullptr;
    SQJitCode code, math;

    // A pure forwarding method passes its two parameters unchanged and
    // tail-calls a method on the same receiver. All three scratch slots must
    // be overwritten by the target. Its closure and root remain independent.
    bool forward(SQFunctionProto *p, SQObjectPtr *stack, SQClosure *closure)
    {
        if(!closure || closure->_function != p || closure->_env || p->_bgenerator ||
            p->_varparams || p->_ndefaultparams || p->_nparameters != 2 ||
            p->_stacksize != 5 || p->_ninstructions != 4) return false;
        const auto *i = p->_instructions;
        if(i[0].op != _OP_PREPCALLK || i[0]._arg0 != 2 || i[0]._arg2 != 0 || i[0]._arg3 != 3 ||
            i[0]._arg1 < 0 || i[0]._arg1 >= p->_nliterals ||
            i[1].op != _OP_MOVE || i[1]._arg0 != 4 || i[1]._arg1 != 1 ||
            i[2].op != _OP_TAILCALL || i[2]._arg0 != 2 || i[2]._arg1 != 2 ||
            i[2]._arg2 != 3 || i[2]._arg3 != 2 ||
            i[3].op != _OP_RETURN || i[3]._arg0 == 0xff || i[3]._arg1 != 2) return false;
        auto *cls = _instance(stack[0])->_class;
        auto *member = cls->_members->GetRawSlot(p->_literals[i[0]._arg1]);
        if(!member || !_ismethod(*member)) return false;
        method_index = _member_idx(*member);
        const auto &target = cls->_methods[method_index].val;
        if(sq_type(target) != OT_CLOSURE) return false;
        SQClosure *callee = _closure(target);
        auto *body = callee->_function;
        method_cache = p->MemberCacheAt(0);
        method = SQObjectPtr(callee->GetWeakRef(OT_CLOSURE));
        return method_cache && body->_nparameters == 2 && body->_sharedstate == p->_sharedstate &&
            build(body, stack, callee) && result == 2 && written.size() >= 3 && written[2] == 4;
    }

    bool build(SQFunctionProto *p, SQObjectPtr *stack, SQClosure *closure)
    {
        if(!p || !stack || !closure || closure->_function != p || closure->_env ||
            p->_bgenerator || p->_varparams || p->_ndefaultparams ||
            p->_nparameters < 1 || p->_nparameters > 8 || p->_stacksize < p->_nparameters ||
            p->_stacksize > 64 || p->_ninstructions < 3 || p->_ninstructions > 192 ||
            sq_type(stack[0]) != OT_INSTANCE) return false;
        SQBytecodeAnalysis analysis;
        if(!analysis.Build(p->_instructions, p->_ninstructions, p->_stacksize)) return false;
        SQJitNativeCodeBuffer buf;
        if(!sqjit_native_emit_push_rbp(&buf) || !sqjit_native_emit_push_abi_preserved_arg_regs(&buf) ||
            !sqjit_native_emit_push_r12(&buf) || !sqjit_native_emit_push_r13(&buf) ||
            !sqjit_native_emit_mov_r13_rdi(&buf) || !sqjit_native_emit_mov_rbp_rsp(&buf) ||
            !sqjit_native_emit_alloc_frame(&buf, (p->_stacksize * 8 + 15) & ~15)) return false;
        buf.cache_floats = true;
        // Unknown scratch cannot be read. Integer fields are specialized to
        // their observed values for small tag/dimension dispatch branches.
        std::vector<SQObjectType> type(p->_stacksize, OT_NULL);
        std::vector<SQObjectPtr> value(p->_stacksize);
        for(SQInteger n = 0; n < p->_nparameters; ++n) {
            type[n] = sq_type(stack[n]);
            Parameter param{type[n], SQObjectPtr()};
            if(type[n] == OT_INSTANCE) {
                auto *cls = _instance(stack[n])->_class;
                if(!cls->_locked) return false;
                param.klass = SQObjectPtr(cls->GetWeakRef(OT_CLASS));
            } else if(type[n] != OT_FLOAT || !sqjit_native_emit_mov_xmm0_stack_float_value(&buf, n) ||
                !sqjit_native_emit_mov_local_float_xmm0(&buf, n)) return false;
            params.push_back(param);
        }
        for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
            const auto &i = p->_instructions[ip];
            const SQInteger dst = i._arg0, src = i._arg1, arg = i._arg2;
            if(i.op == _OP_LINE) continue;
            if(i.op == _OP_JZ || i.op == _OP_JMP || i.op == _OP_JCMP) {
                if(src < 0) return false;
                bool take = true;
                if(i.op == _OP_JZ) {
                    if(type[dst] != OT_BOOL) return false;
                    take = SQVM::IsFalse(value[dst]);
                } else if(i.op == _OP_JCMP) {
                    if(type[dst] != OT_INTEGER || type[arg] != OT_INTEGER) return false;
                    auto a = _integer(value[arg]), b = _integer(value[dst]);
                    switch(i._arg3) {
                    case CMP_GE: take = a < b; break;
                    case CMP_G: take = a <= b; break;
                    case CMP_LE: take = a > b; break;
                    case CMP_L: take = a >= b; break;
                    default: return false;
                    }
                }
                if(take) ip += src;
                continue;
            }
            if(dst < p->_nparameters || dst >= p->_stacksize) return false;
            switch(i.op) {
            case _OP_GETK: {
                if(src < 0 || src >= p->_nliterals || sq_type(p->_literals[src]) != OT_STRING ||
                    arg >= p->_nparameters || type[arg] != OT_INSTANCE) return false;
                auto *instance = _instance(stack[arg]);
                auto *member = instance->_class->_members->GetRawSlot(p->_literals[src]);
                if(!member || !_isfield(*member)) return false;
                SQInteger index = _member_idx(*member);
                auto &field = instance->_values[index];
                type[dst] = sq_type(field);
                if(type[dst] == OT_INTEGER) value[dst] = field;
                else if(type[dst] != OT_FLOAT || !sqjit_native_emit_mov_rax_stack_value(&buf, arg) ||
                    !sqjit_native_emit_u8(&buf, 0xf2) || !sqjit_native_emit_u8(&buf, 0x0f) ||
                    !sqjit_native_emit_u8(&buf, 0x10) || !sqjit_native_emit_u8(&buf, 0x80) ||
                    !sqjit_native_emit_i32(&buf, offsetof(SQInstance, _values) +
                        index * sizeof(SQObjectPtr) + offsetof(SQObject, _unVal)) ||
                    !sqjit_native_emit_mov_local_float_xmm0(&buf, dst)) return false;
                auto *cache = p->MemberCacheAt(ip);
                if(!cache) return false;
                fields.push_back({arg, index, type[dst], type[dst] == OT_INTEGER ? _integer(field) : 0, cache});
                break;
            }
            case _OP_LOADINT:
                type[dst] = OT_INTEGER;
                value[dst] = sqjit_loadint_value(i);
                break;
            case _OP_LOAD:
                if(src < 0 || src >= p->_nliterals || sq_type(p->_literals[src]) != OT_FLOAT ||
                    !sqjit_native_emit_mov_local_float_const(&buf, dst, _float(p->_literals[src]))) return false;
                type[dst] = OT_FLOAT;
                break;
            case _OP_EQ: case _OP_NE:
                if(i._arg3 || type[src] != OT_INTEGER || type[arg] != OT_INTEGER) return false;
                value[dst] = (_integer(value[src]) == _integer(value[arg])) == (i.op == _OP_EQ);
                type[dst] = OT_BOOL;
                break;
            case _OP_ADD: case _OP_SUB: case _OP_MUL:
                if(type[arg] != OT_FLOAT || type[src] != OT_FLOAT ||
                    !sqjit_native_emit_float_binary(&buf, (SQOpcode)i.op, dst, arg, src)) return false;
                type[dst] = OT_FLOAT;
                break;
            case _OP_NEG:
                if(type[src] != OT_FLOAT || !sqjit_native_emit_negation(&buf, dst, src, true)) return false;
                type[dst] = OT_FLOAT;
                break;
            case _OP_PREPCALLK:
                if(src < 0 || src >= p->_nliterals || sq_type(p->_literals[src]) != OT_STRING ||
                    i._arg3 <= dst) return false;
                if(type[arg] == OT_FLOAT) {
                    if(sq_type(conversion) != OT_NULL || ip + 1 >= p->_ninstructions ||
                        i._arg3 + 2 >= p->_stacksize) return false;
                    conversion = p->_literals[src];
                    conversion_cache = p->MemberCacheAt(ip);
                    const auto &call = p->_instructions[++ip];
                    if(call.op != _OP_CALL || call._arg0 != dst || call._arg1 != dst ||
                        call._arg2 != i._arg3 || call._arg3 != 1 ||
                        !sqjit_native_emit_copy_float(&buf, dst, arg) ||
                        !sqjit_native_emit_copy_float(&buf, i._arg3, dst) ||
                        !sqjit_native_emit_copy_float(&buf, i._arg3+1, dst)) return false;
                    type[dst] = type[i._arg3] = type[i._arg3+1] = OT_FLOAT;
                    break;
                }
                if(arg != 0 || result >= 0) return false;
                lookup_cache = p->MemberCacheAt(ip);
                key = p->_literals[src];
                result = dst;
                type[dst] = OT_CLASS;
                type[i._arg3] = OT_INSTANCE;
                break;
            case _OP_GETOUTER:
                if(result >= 0 || src < 0 || src >= p->_noutervalues) return false;
                outer = src;
                result = dst;
                type[dst] = OT_CLASS;
                break;
            case _OP_MOVE:
                if(src != 0 || outer < 0) return false;
                type[dst] = OT_INSTANCE;
                break;
            case _OP_TAILCALL: {
                if(dst != result || src != result || type[dst] != OT_CLASS || arg <= dst ||
                    i._arg3 < 2 || type[arg] != OT_INSTANCE || ip + 1 >= p->_ninstructions) return false;
                const auto &ret = p->_instructions[ip+1];
                if(ret.op != _OP_RETURN || ret._arg0 == 0xff || ret._arg1 != result) return false;
                SQClass *cls = resolve(closure, _instance(stack[0])->_class);
                SQObjectPtr ctor;
                if(!cls || !cls->_all_scalar_defaults || !cls->GetConstructor(ctor) ||
                    sq_type(ctor) != OT_CLOSURE) return false;
                SQClosure *callee = _closure(ctor);
                SQFunctionProto *cp = callee->_function;
                base = arg;
                count = i._arg3;
                auto missing = cp->_nparameters - count;
                if(missing < 0 || missing > cp->_ndefaultparams || cp->_nparameters > 64 ||
                    cp->_sharedstate != p->_sharedstate) return false;
                constructor = SQObjectPtr(callee->GetWeakRef(OT_CLOSURE));
                std::vector<SQObjectType> tags(type.begin()+base, type.begin()+base+count);
                // OT_NULL means unread scratch here. Only actual default
                // parameters may supply nulls to the initializer.
                if(std::find(tags.begin(), tags.end(), OT_NULL) != tags.end()) return false;
                for(SQInteger n = cp->_ndefaultparams - missing; n < cp->_ndefaultparams; ++n)
                    tags.push_back(sq_type(callee->_defaultparams[n]));
                // A final conversion gives temp_reg a known owner regardless
                // of which GET or PREPCALL preceded the constructor.
                if(!init.build(callee, cls, tags) || sq_type(init.conversion_key) == OT_NULL ||
                    !sqjit_number_conversion_guard(callee, &init.conversion_key)) return false;
                for(SQInteger n = p->_nparameters; n < p->_stacksize; ++n) {
                    if(type[n] == OT_NULL) continue;
                    written.push_back(n);
                    if(n == base || n == result) continue;
                    if(type[n] == OT_FLOAT) {
                        if(!sqjit_native_emit_store_stack_float_from_local(&buf, n, n)) return false;
                    } else if(type[n] == OT_INTEGER || type[n] == OT_BOOL)
                        constants.emplace_back(n, value[n]);
                    else return false;
                }
                return sqjit_native_emit_mov_rsp_rbp(&buf) && emit_baseline_return(buf) &&
                    math.Install(buf.Bytes(), buf.size);
            }
            default: return false;
            }
        }
        return false;
    }

    static SQInteger run(SQObjectPtr *stack, SQObjectPtr *out, SQClosure *closure, NumericFactory *plan)
    {
        if(!closure || closure->_function != plan->owner || !out) return 0;
        auto *p = closure->_function;
        auto &ctx = sqjit_context(p->_sharedstate);
        SQVM *vm = ctx.active_vm;
        SQJitCallWindow window{};
        if(!vm || !stack || ctx.active_logs || vm->_debughook || !vm->ci || closure->_env ||
            !SQJitCallWindow::Locate(vm, stack, window) || window.live < p->_nparameters ||
            stack < vm->_stack._vals + vm->_stackbase ||
            vm->_nnativecalls >= MAX_NATIVE_CALLS - 1 ||
            (vm->_openouters && vm->_openouters->_valptr >= stack)) return 0;
        for(SQInteger n = 0; n < p->_nparameters; ++n) {
            const auto &param = plan->params[n];
            if(sq_type(stack[n]) != param.tag || (param.tag == OT_INSTANCE &&
                _instance(stack[n])->_class->_weakref != _weakref(param.klass))) return 0;
        }
        SQClass *receiver = _instance(stack[0])->_class;
        if(plan->method_index >= 0) {
            const auto &target = receiver->_methods[plan->method_index].val;
            const auto &owner = plan->method_cache->_owner;
            if(sq_type(target) != OT_CLOSURE || _closure(target)->_weakref != _weakref(plan->method) ||
                _closure(target)->_env || (sq_type(owner) != OT_NULL &&
                    (sq_type(owner) != OT_CLASS || _class(owner) != receiver))) return 0;
            closure = _closure(target);
            p = closure->_function;
        }
        auto *cls = plan->resolve(closure, receiver);
        if(!cls || cls->_weakref != _weakref(plan->init.klass) || !cls->_all_scalar_defaults ||
            cls->_constructoridx < 0) return 0;
        const auto &ctor = cls->_methods[cls->_constructoridx].val;
        if(sq_type(ctor) != OT_CLOSURE || _closure(ctor)->_weakref != _weakref(plan->constructor)) return 0;
        SQClosure *callee = _closure(ctor);
        auto *cp = callee->_function;
        SQInteger end = plan->base + cp->_stacksize;
        if(callee->_env || std::max(end, p->_stacksize) + MIN_STACK_OVERHEAD > window.capacity ||
            !plan->init.bindings_match(vm, callee, cls) ||
            (sq_type(plan->conversion) != OT_NULL && !sqjit_number_conversion_guard(closure, &plan->conversion)) ||
            (plan->conversion_cache && sq_type(plan->conversion_cache->_owner) != OT_NULL) ||
            (plan->lookup_cache && sq_type(plan->lookup_cache->_owner) != OT_NULL)) return 0;
        SQObjectPtr *args = stack + plan->base;
        if(!plan->init.spill_safe(args, cp->_stacksize)) return 0;
        SQObjectPtr *defaults = callee->_defaultparams + (cp->_ndefaultparams - (cp->_nparameters - plan->count));
        for(SQInteger n = plan->count; n < cp->_nparameters; ++n)
            if(sq_type(defaults[n-plan->count]) != plan->init.tags[n]) return 0;
        bool cold = false;
        for(const auto &f : plan->fields) {
            SQInstance *instance = _instance(stack[f.param]);
            const auto &v = instance->_values[f.index];
            if(sq_type(v) != f.tag || (f.tag == OT_INTEGER && _integer(v) != f.integer)) return 0;
            if(sq_type(f.cache->_owner) == OT_NULL) cold = true;
            else if(sq_type(f.cache->_owner) != OT_CLASS || _class(f.cache->_owner) != instance->_class) return 0;
        }
        // Stack windows overlap. Account for all aliases together, including
        // the displaced GET temporary, before dropping even one reference.
        const SQInteger limit = std::max(end, p->_stacksize) + 1;
        auto safe = [&](const SQObjectPtr &v) {
            if(!ISREFCOUNTED(sq_type(v)) || (sq_type(v) == OT_STRING && !_string(v)->_weakref)) return true;
            for(SQInteger n = 0; n < p->_nparameters; ++n)
                if(sq_type(v) == sq_type(stack[n]) && _rawval(v) == _rawval(stack[n])) return true;
            // An unobserved temporary instance of the pinned receiver class
            // may be recycled if it owns neither children nor a release hook.
            if(sq_type(v) == OT_INSTANCE && _instance(v)->_class == receiver &&
                !_instance(v)->_hook && !_instance(v)->_weakref && !receiver->_udsize) {
                for(SQUnsignedInteger n = 0; n < receiver->_defaultvalues.size(); ++n)
                    if(ISREFCOUNTED(sq_type(_instance(v)->_values[n]))) return false;
                return true;
            }
            SQUnsignedInteger drops = sq_type(v) == sq_type(vm->temp_reg) && _rawval(v) == _rawval(vm->temp_reg);
            for(SQInteger n = p->_nparameters; n < limit; ++n)
                if(sq_type(v) == sq_type(stack[n]) && _rawval(v) == _rawval(stack[n])) ++drops;
            return SQJitWriteLog::CanReleaseInContext(ctx, v, drops);
        };
        if(!safe(vm->temp_reg)) return 0;
        for(SQInteger n = p->_nparameters; n < limit; ++n)
            if(!safe(stack[n])) return 0;

        // From here through return there are no callbacks or speculative exits.
        if(plan->method_cache && sq_type(plan->method_cache->_owner) == OT_NULL) {
            plan->method_cache->SetOwner(receiver);
            plan->method_cache->_kind = SQ_MEMBER_CACHE_INSTANCE_METHOD;
            plan->method_cache->_index = plan->method_index;
        }
        if(cold) for(const auto &f : plan->fields) {
            f.cache->SetOwner(_instance(stack[f.param])->_class);
            f.cache->_kind = SQ_MEMBER_CACHE_INSTANCE_FIELD;
            f.cache->_index = f.index;
        }
        for(auto n : plan->written) if(ISREFCOUNTED(sq_type(stack[n]))) stack[n].Null();
        reinterpret_cast<void (*)(SQObjectPtr *)>(plan->math.Entry())(stack);
        for(const auto &c : plan->constants) stack[c.first] = c.second;
        SQInstance *instance = cls->CreateInstance();
        stack[plan->result] = instance;
        args[0] = instance;
        for(SQInteger n = plan->count; n < cp->_nparameters; ++n) args[n] = defaults[n-plan->count];
        plan->init.apply(vm, instance, args, cp->_stacksize, window.live - plan->base);
        *out = instance;
        for(SQInteger n = window.live; n < limit; ++n) stack[n].Null();
        return SQ_JIT_NATIVE_RETURNED;
    }
};

bool try_factory(SQFunctionProto *p, SQObjectPtr *stack, SQClosure *closure, SQJitNative *native)
{
    if(!p || !stack || p->_nparameters < 1 || sq_type(stack[0]) != OT_INSTANCE) return false;
    std::unique_ptr<NumericFactory> plan(new NumericFactory);
    if(p->_ninstructions == 4 && p->_instructions[0].op == _OP_PREPCALLK) {
        if(!plan->forward(p, stack, closure)) return false;
    } else if(!plan->build(p, stack, closure)) return false;
    plan->owner = p;
    SQInteger result = plan->result;
    if(!install_frame_plan(native, std::move(plan), result)) return false;
    native->_requires_vm_frame = false;
    native->_stack_live_slots = p->_nparameters;
    return true;
}
} // namespace
