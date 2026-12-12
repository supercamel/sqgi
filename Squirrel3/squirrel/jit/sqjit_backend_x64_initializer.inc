// Specialize scalar initialization after StartCall has expanded defaults.
// Only follow branches decided by guarded tags. A failed check must leave
// every field, the VM temporary and the borrowed caller window untouched.
namespace {
// GETK and PREPCALLK on slot zero try the instance, _get and its
// default delegate before the closure's own root. Recheck each lookup,
// including mutable outer cells, without calling user code.
struct ClassLookup {
    SQObjectPtr key;
    SQInteger outer = -1;

    SQClass *resolve(SQClosure *closure, SQClass *receiver) const
    {
        SQObjectPtr *slot;
        if(outer >= 0) {
            const auto &cell = closure->_outervalues[outer];
            if(sq_type(cell) != OT_OUTER) return nullptr;
            slot = _outer(cell)->_valptr;
        } else {
            if(!closure->_root || sq_type(closure->_root->_obj) != OT_TABLE ||
                receiver->_members->GetRawSlot(key) || !receiver->MtGetIgnoresString() ||
                _table(closure->_function->_sharedstate->_instance_default_delegate)->GetRawSlot(key))
                return nullptr;
            slot = _table(closure->_root->_obj)->GetRawSlot(key);
        }
        return slot && sq_type(*slot) == OT_CLASS ? _class(*slot) : nullptr;
    }
};

struct Initializer {
    struct Value {
        SQObjectPtr literal;
        SQInteger source = -1;
        bool convert = false;
        bool defined = false;

        Value() = default;
        explicit Value(const SQObjectPtr &v) : literal(v), defined(true) {}
        SQObjectType type(const std::vector<SQObjectType> &tags) const {
            return convert ? OT_FLOAT : source < 0 ? sq_type(literal) : tags[source];
        }
        void write(SQObjectPtr &dest, SQObjectPtr *args) const {
            if(source < 0) dest = literal;
            else if(convert) dest = tofloat(args[source]);
            else dest = args[source];
        }
    };
    struct Store { SQInteger index; Value value; };
    SQFunctionProto *owner = nullptr; // The prototype owns this artifact.
    std::vector<Store> fields, scratch;
    std::vector<SQObjectType> tags;
    std::vector<ClassLookup> type_checks;
    SQObjectPtr conversion_key;
    SQInteger clear_to = -1;
    SQObjectPtr klass;
    SQJitCode code;

    bool build(SQClosure *closure, SQClass *cls, const std::vector<SQObjectType> &args)
    {
        auto *p = closure->_function;
        if(!cls->_locked || closure->_env || p->_bgenerator || p->_varparams ||
            p->_nparameters < 2 || p->_nparameters != (SQInteger)args.size() ||
            p->_stacksize < p->_nparameters || p->_stacksize > 64 ||
            p->_ninstructions < 1 || p->_ninstructions > 256) return false;
        SQBytecodeAnalysis analysis;
        if(!analysis.Build(p->_instructions, p->_ninstructions, p->_stacksize)) return false;
        owner = p;
        tags = args;
        klass = SQObjectPtr(cls->GetWeakRef(OT_CLASS));
        std::vector<Value> slots(p->_stacksize);
        for(SQInteger n = 1; n < p->_nparameters; ++n) {
            if(tags[n] != OT_FLOAT && tags[n] != OT_INTEGER && tags[n] != OT_NULL) return false;
            slots[n].source = n;
            slots[n].defined = true;
        }
        auto literal = [&](SQInteger n, Value &v) {
            if(n < 0 || n >= p->_nliterals) return false;
            const SQObjectPtr &o = p->_literals[n];
            if(sq_type(o) != OT_STRING && !sq_isnumeric(o)) return false;
            v = Value(o);
            return true;
        };
        for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
            const auto &i = p->_instructions[ip];
            const SQInteger dst = i._arg0, src = i._arg1;
            if(i.op == _OP_LINE) continue;
            if(i.op == _OP_RETURN) {
                if(dst != 0xff || fields.empty() ||
                    (!type_checks.empty() && sq_type(conversion_key) == OT_NULL)) return false;
                for(SQInteger n = p->_nparameters; n < p->_stacksize; ++n)
                    if(slots[n].defined) scratch.push_back({n, slots[n]});
                return true;
            }
            if(i.op == _OP_JZ || i.op == _OP_JMP) {
                if(src < 0) return false;
                if(i.op == _OP_JZ) {
                    if(sq_type(slots[dst].literal) != OT_BOOL) return false;
                    if(!SQVM::IsFalse(slots[dst].literal)) continue;
                }
                ip += src;
                continue;
            }
            if(i.op == _OP_SET) {
                const auto &key = slots[i._arg2].literal;
                const Value &v = slots[i._arg3];
                if(src != 0 || dst != 0xff || sq_type(key) != OT_STRING ||
                    !v.defined || ISREFCOUNTED(v.type(tags))) return false;
                auto *member = cls->_members->GetRawSlot(key);
                if(!member || !_isfield(*member)) return false;
                fields.push_back({_member_idx(*member), v});
                continue;
            }
            if(dst < p->_nparameters || dst >= p->_stacksize) return false;
            switch(i.op) {
            case _OP_LOAD: case _OP_DLOAD:
                if(!literal(src, slots[dst])) return false;
                if(i.op == _OP_DLOAD && (i._arg2 < p->_nparameters ||
                    !literal(i._arg3, slots[i._arg2]))) return false;
                break;
            case _OP_LOADINT: slots[dst] = Value(SQObjectPtr(sqjit_loadint_value(i))); break;
            case _OP_LOADNULLS:
                if(src != 1) return false;
                slots[dst] = Value(SQObjectPtr());
                break;
            case _OP_GETK: case _OP_GETOUTER: {
                // A scalar can never be an instance, but instanceof still
                // raises when its right operand ceases to be a class.
                if(sq_type(conversion_key) != OT_NULL || ip + 1 >= p->_ninstructions) return false;
                const auto &test = p->_instructions[ip+1];
                if(test.op != _OP_INSTANCEOF || test._arg1 != dst || test._arg0 != dst ||
                    !slots[test._arg2].defined || test._arg2 == dst) return false;
                ClassLookup lookup;
                if(i.op == _OP_GETK) {
                    if(i._arg2 != 0 || src < 0 || src >= p->_nliterals ||
                        sq_type(p->_literals[src]) != OT_STRING) return false;
                    lookup.key = p->_literals[src];
                } else {
                    if(src < 0 || src >= p->_noutervalues) return false;
                    lookup.outer = src;
                }
                if(!lookup.resolve(closure, cls)) return false;
                type_checks.push_back(lookup);
                slots[dst] = Value(SQObjectPtr(false));
                ++ip;
                break;
            }
            case _OP_TYPEOF: {
                auto t = slots[src].type(tags);
                if(t != OT_FLOAT && t != OT_INTEGER) return false;
                slots[dst] = Value((*p->_sharedstate->_types)[t == OT_FLOAT ? 1 : 0]);
                break;
            }
            case _OP_EQ: case _OP_NE: {
                Value rhs;
                if(i._arg3) {
                    if(!literal(src, rhs)) return false;
                } else rhs = slots[src];
                const auto &lhs = slots[i._arg2];
                if(!lhs.defined || !rhs.defined) return false;
                const auto a = lhs.type(tags), b = rhs.type(tags);
                bool equal;
                if(a == OT_NULL || b == OT_NULL) equal = a == b;
                else if(a == OT_STRING && b == OT_STRING)
                    SQVM::IsEqual(lhs.literal, rhs.literal, equal);
                else return false;
                slots[dst] = Value(SQObjectPtr(i.op == _OP_EQ ? equal : !equal));
                break;
            }
            case _OP_PREPCALL: {
                // The compiler loads the key into the call destination.
                // PREPCALL swaps that key into temp_reg. The native callback
                // pushes one result which can overlap a live caller slot.
                if(++ip >= p->_ninstructions || src != dst || i._arg3 <= dst) return false;
                const auto &call = p->_instructions[ip];
                const auto &key = slots[src].literal;
                Value arg = slots[i._arg2];
                if(call.op != _OP_CALL || call._arg0 != dst || call._arg1 != dst ||
                    call._arg2 != i._arg3 || call._arg3 != 1 || arg.source < 1 ||
                    (arg.type(tags) != OT_FLOAT && arg.type(tags) != OT_INTEGER) ||
                    sq_type(key) != OT_STRING || (sq_type(conversion_key) != OT_NULL &&
                    _string(conversion_key) != _string(key))) return false;
                conversion_key = key;
                slots[i._arg3] = arg;
                arg.convert = true;
                slots[dst] = arg;
                if(i._arg3 + 1 < p->_stacksize) slots[i._arg3 + 1] = arg;
                clear_to = std::max(clear_to, SQInteger(i._arg3 + 2));
                break;
            }
            default: return false;
            }
        }
        return false;
    }

    bool bindings_match(SQVM *vm, SQClosure *closure, SQClass *cls) const
    {
        for(const auto &lookup : type_checks)
            if(!lookup.resolve(closure, cls)) return false;
        if(sq_type(conversion_key) == OT_NULL) return true;
        return vm->_nnativecalls < MAX_NATIVE_CALLS && sqjit_number_conversion_guard(closure, &conversion_key);
    }

    // CallNative pushes the result at newtop and LeaveFrame clears through
    // the next slot inclusively. These can both lie inside the parent frame.
    bool spill_safe(SQObjectPtr *stack, SQInteger size) const
    {
        for(SQInteger n = size; n <= clear_to; ++n)
            if(ISREFCOUNTED(sq_type(stack[n]))) return false;
        return true;
    }

    void apply(SQVM *vm, SQInstance *instance, SQObjectPtr *stack, SQInteger size, SQInteger live) const
    {
        for(SQInteger n = size; n <= clear_to; ++n) stack[n].Null();
        for(const Store &s : fields) s.value.write(instance->_values[s.index], stack);
        if(sq_type(conversion_key) != OT_NULL) vm->temp_reg = conversion_key;
        for(const Store &s : scratch) {
            if(s.index >= live) break;
            s.value.write(stack[s.index], stack);
        }
    }

    static SQInteger run(SQObjectPtr *stack, SQObjectPtr *, SQClosure *closure, Initializer *plan)
    {
        if(!closure || closure->_function != plan->owner) return 0;
        auto *p = closure->_function;
        auto &ctx = sqjit_context(p->_sharedstate);
        SQVM *vm = ctx.active_vm;
        if(!vm || ctx.active_logs || vm->_debughook || !vm->ci ||
            &vm->_stack._vals[vm->_stackbase] != stack || vm->ci->_target != -1 ||
            vm->_top != vm->_stackbase + p->_stacksize || vm->_top + 1 >= (SQInteger)vm->_stack.size() ||
            !plan->spill_safe(stack, p->_stacksize) ||
            (vm->_openouters && vm->_openouters->_valptr >= stack) ||
            sq_type(stack[0]) != OT_INSTANCE || closure->_env ||
            _instance(stack[0])->_class->_weakref != _weakref(plan->klass)) return 0;
        for(SQInteger n = 1; n < p->_nparameters; ++n)
            if(sq_type(stack[n]) != plan->tags[n]) return 0;
        SQInstance *instance = _instance(stack[0]);
        for(const Store &s : plan->fields)
            if(ISREFCOUNTED(sq_type(instance->_values[s.index]))) return 0;
        for(const Store &s : plan->scratch) {
            const auto &old = stack[s.index];
            if(ISREFCOUNTED(sq_type(old)) && (sq_type(old) != OT_STRING || _string(old)->_weakref)) return 0;
        }
        if(!plan->bindings_match(vm, closure, instance->_class) ||
            (sq_type(plan->conversion_key) != OT_NULL &&
             !SQJitWriteLog::CanReleaseInContext(ctx, vm->temp_reg))) return 0;
        plan->apply(vm, instance, stack, p->_stacksize, vm->ci->_prevtop - vm->ci->_prevstkbase);
        return SQ_JIT_NATIVE_RETURNED;
    }
};

// Tail-call a helper with the artifact as the fourth platform ABI argument.
template<class Plan>
bool install_frame_plan(SQJitNative *native, std::unique_ptr<Plan> plan, SQInteger result)
{
    SQJitNativeCodeBuffer buf;
    if(!sqjit_native_emit_u8(&buf, SQJIT_ABI_WIN64 ? 0x49 : 0x48) ||
        !sqjit_native_emit_u8(&buf, 0xb9) ||
        !sqjit_native_emit_i64(&buf, (SQInteger)(uintptr_t)plan.get()) ||
        !sqjit_native_emit_mov_rax_ptr(&buf, (const void *)Plan::run) ||
        !sqjit_native_emit_u8(&buf, 0xff) || !sqjit_native_emit_u8(&buf, 0xe0) ||
        !plan->code.Install(buf.Bytes(), buf.size)) return false;
    void *entry = plan->code.Entry();
    native->_code.SetExternal(entry, plan.release(), [](void *owner) { delete static_cast<Plan *>(owner); });
    native->_requires_vm_frame = true;
    native->_frame_return = result;
    return true;
}

bool try_initializer(SQFunctionProto *p, SQObjectPtr *stack, SQClosure *closure, SQJitNative *native)
{
    if(!p || !closure || closure->_function != p || !stack || p->_nparameters < 2 ||
        p->_nparameters > 64 || p->_nparameters > p->_stacksize || sq_type(stack[0]) != OT_INSTANCE)
        return false;
    auto *cls = _instance(stack[0])->_class;
    SQObjectPtr ctor;
    if(!cls->GetConstructor(ctor) || sq_type(ctor) != OT_CLOSURE || _closure(ctor) != closure) return false;
    std::unique_ptr<Initializer> plan(new Initializer);
    std::vector<SQObjectType> tags;
    for(SQInteger n = 0; n < p->_nparameters; ++n) tags.push_back(sq_type(stack[n]));
    return plan->build(closure, cls, tags) && install_frame_plan(native, std::move(plan), -1);
}
} // namespace
