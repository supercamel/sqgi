/* Abstract execution and escape analysis for a single bounded path. */
struct Builder {
    Trace &t;
    Emitter machine;
    SQSharedState *ss;
    std::deque<Object> objects;
    std::map<SQRefCounted *, int> external;
    std::set<SQRefCounted *> seen;
    std::set<SQFunctionProto *> checked;
    std::map<SQMemberCache *, Trace::Cache> cacheEffects;
    std::map<std::pair<SQWeakRef *, SQString *>, Value> globals;
    std::set<SQClosure *> roots;
    std::set<SQWeakRef *> tables;
    std::map<std::pair<bool, SQString *>, Value> delegates;
    std::map<std::pair<SQClosure *, int>, Value> outers;
    std::map<std::pair<int, int>, int> closedOuterObjs; // (clObj or -(staticId), outerIdx) -> outerObj
    std::map<std::pair<SQClosure *, int>, int> staticOuterObjs;
    std::map<std::pair<int, int>, Value> dynElements; // (arrayObj, idxCell) -> Value
    std::set<SQString *> absent;
    std::vector<Value> slots;
    std::vector<Value> entryArgs;
    std::set<int> escapes;
    std::set<std::pair<int, int>> identities;
    bool valid = true;
    bool hasInstance = false;
    int maxDepth = 0;
    int metaDepth = 0;
    SQFunctionProto *current = nullptr;
    int pc = -1;
    Builder(Trace &trace, SQSharedState *state) : t(trace), machine(trace), ss(state), slots(MaxSlots)
    {
        for(int i = 0; i < MaxSlots; ++i) slots[i].original = i;
    }
    bool reject(int line)
    {
        if(valid && sqjit_context(ss).trace && current)
            scprintf(_SC("[sqjit] trace reject %s/%d at %s/%d ip=%d op=%d line=%d\n"),
                     sqjit_diag_proto_name(t.entry->_function), (int)t.entry->_function->_ninstructions,
                     sqjit_diag_proto_name(current), (int)current->_ninstructions, pc,
                     pc >= 0 && pc < current->_ninstructions ? (int)current->_instructions[pc].op : -1, line);
        valid = false;
        return false;
    }
    Value invalid(int line)
    {
        reject(line);
        return {};
    }
    void witness(const SQObject &o)
    {
        if(ISREFCOUNTED(sq_type(o)) && seen.insert(_refcounted(o)).second)
            t.witnesses.emplace_back(_refcounted(o)->GetWeakRef(sq_type(o)));
    }
    Value input(Input::Source source, int base, int index, const SQObject &x,
                const SQObject &key = SQObjectPtr(), SQClosure *ownerClosure = nullptr);
    int loadClosedOuter(SQClosure *cl, int clObj, int outerIdx);
    Value get(SQClosure *cl, int clObj, Value self, Value key, bool global);
    bool set(Value self, Value key, Value value, bool add);
    Value arithmetic(int op, Value a, Value b, int top, int depth);
    Value bitwise(SQUnsignedInteger op, Value a, Value b);
    Value compare(int op, Value a, Value b);
    bool truth(Value v);
    bool native(SQNativeClosure *fn, int base, int count, int top, Value &ret);
    bool evaluate(SQClosure *cl, int clObj, int base, int nargs, int parent, int depth, Value &ret, int inherited = 0);
    bool escape(Value v, int depth = 0);
    bool build(SQClosure *cl, SQObjectPtr *stack);
};

Value Builder::input(Input::Source source, int base, int index, const SQObject &x, const SQObject &key,
                     SQClosure *ownerClosure)
{
    Value v(x);
    bool isAlias = false;
    switch(sq_type(x)) {
    case OT_FLOAT: v.cell = machine.reserveFloat(_float(x)); break;
    case OT_INTEGER: v.cell = machine.reserveInt(_integer(x)); break;
    case OT_BOOL:
    case OT_NULL: break;
    case OT_CLOSURE:
        if(source == Input::DynElement) {
            auto *cl = _closure(x);
            if(!cl || cl->_env || !cl->_function) return invalid(__LINE__);
            auto it = external.emplace(_refcounted(x), (int)objects.size());
            v.object = it.first->second;
            isAlias = !it.second;
            if(it.second) {
                witness(SQObjectPtr(cl->_function));
                objects.emplace_back(x, nullptr, false, cl->_function);
            }
            break;
        }
        witness(x);
        break;
    case OT_NATIVECLOSURE:
    case OT_CLASS:
    case OT_STRING: witness(x); break;
    case OT_OUTER: {
        auto *outer = _outer(x);
        if(!outer || outer->_valptr != &outer->_value) return invalid(__LINE__);
        auto it = external.emplace(_refcounted(x), (int)objects.size());
        v.object = it.first->second;
        isAlias = !it.second;
        if(it.second) objects.emplace_back(x, nullptr, false);
        break;
    }
    case OT_ARRAY:
    case OT_INSTANCE:
    case OT_TABLE: {
        auto it = external.emplace(_refcounted(x), (int)objects.size());
        v.object = it.first->second;
        isAlias = !it.second;
        if(sq_type(x) == OT_INSTANCE) hasInstance = true;
        if(it.second) {
            SQClass *cls = sq_type(x) == OT_INSTANCE ? _instance(x)->_class : nullptr;
            if(cls) {
                if(!cls->_locked) return invalid(__LINE__);
                witness(SQObjectPtr(cls));
            }
            objects.emplace_back(x, cls, false);
        }
        break;
    }
    default: return invalid(__LINE__);
    }
    t.inputs.emplace_back(source, base, index, v, key);
    t.inputs.back().alias = isAlias;
    t.inputs.back().closure = ownerClosure;
    machine.addInputStep((int)t.inputs.size() - 1);
    return v;
}

int Builder::loadClosedOuter(SQClosure *cl, int clObj, int outerIdx)
{
    if(outerIdx < 0 || outerIdx >= cl->_function->_noutervalues ||
       sq_type(cl->_outervalues[outerIdx]) != OT_OUTER) {
        reject(__LINE__);
        return -1;
    }
    auto *outer = _outer(cl->_outervalues[outerIdx]);
    if(!outer || outer->_valptr != &outer->_value) {
        reject(__LINE__);
        return -1;
    }
    if(clObj >= 0) {
        auto key = std::make_pair(clObj, outerIdx);
        auto it = closedOuterObjs.find(key);
        if(it != closedOuterObjs.end()) return it->second;
        Value ov = input(Input::OuterObj, clObj, outerIdx, cl->_outervalues[outerIdx]);
        if(!valid) return -1;
        return closedOuterObjs[key] = ov.object;
    }
    auto key = std::make_pair(cl, outerIdx);
    auto it = staticOuterObjs.find(key);
    if(it != staticOuterObjs.end()) return it->second;
    Value ov = input(Input::OuterObj, -1, outerIdx, cl->_outervalues[outerIdx], SQObjectPtr(), cl);
    if(!valid) return -1;
    return staticOuterObjs[key] = ov.object;
}

Value Builder::get(SQClosure *cl, int clObj, Value self, Value key, bool global)
{
    if(key.original >= 0 || self.original >= 0) return invalid(__LINE__);
    auto k = key.sample;
    auto tag = sq_type(self.sample);
    if(tag == OT_ARRAY && sq_type(k) == OT_INTEGER) {
        auto &obj = objects[self.object];
        auto n = _integer(k);
        if(n < 0 || n > INT32_MAX / (int)sizeof(SQObjectPtr)) return invalid(__LINE__);
        if(key.cell >= 0) {
            if(obj.fresh) {
                machine.guardIntConst(key, n);
                auto it = obj.fields.find((int)n);
                if(it != obj.fields.end()) return it->second;
                return invalid(__LINE__);
            }
            if(n >= _array(obj.sample)->Size()) return invalid(__LINE__);
            auto dkey = std::make_pair(self.object, key.cell);
            auto found = dynElements.find(dkey);
            if(found != dynElements.end()) return found->second;
            Value elem = input(Input::DynElement, self.object, key.cell, _array(obj.sample)->_values[n]);
            if(!valid) return {};
            return dynElements[dkey] = elem;
        }
        auto it = obj.fields.find((int)n);
        if(it != obj.fields.end()) return it->second;
        if(obj.fresh || n >= _array(obj.sample)->Size()) return invalid(__LINE__);
        return obj.fields[(int)n] = input(Input::Element, self.object, (int)n, _array(obj.sample)->_values[n]);
    }
    if(sq_type(k) != OT_STRING || !key.literalKey) return invalid(__LINE__);
    if(tag == OT_INSTANCE || tag == OT_CLASS) {
        auto *cls = tag == OT_INSTANCE ? objects[self.object].cls : _class(self.sample);
        if(!cls->_locked) return invalid(__LINE__);
        auto *member = cls->_members->GetRawSlot(k);
        if(member) {
            int n = _member_idx(*member);
            if(_ismethod(*member)) {
                auto &value = cls->_methods[n].val;
                if(ISREFCOUNTED(sq_type(value)) && sq_type(value) != OT_CLASS && sq_type(value) != OT_STRING &&
                   sq_type(value) != OT_CLOSURE && sq_type(value) != OT_NATIVECLOSURE)
                    return invalid(__LINE__);
                witness(value);
                return value;
            }
            const auto &initial = cls->_defaultvalues[n].val;
            if(tag == OT_CLASS) {
                if(ISREFCOUNTED(sq_type(initial))) return invalid(__LINE__);
                return initial;
            }
            auto &obj = objects[self.object];
            auto it = obj.fields.find(n);
            if(it != obj.fields.end()) return it->second;
            if(obj.fresh) return initial;
            const auto &rawVal = _instance(obj.sample)->_values[n];
            if(!ISREFCOUNTED(sq_type(rawVal))) obj.scalarRead.insert(n);
            return obj.fields[n] = input(Input::Field, self.object, n, rawVal);
        }
        if(clObj >= 0) return invalid(__LINE__);
        if(!global || tag != OT_INSTANCE || !cls->MtGetIgnoresString() ||
           _table(ss->_instance_default_delegate)->GetRawSlot(k))
            return invalid(__LINE__);
        if(!cl->_root || sq_type(cl->_root->_obj) != OT_TABLE) return invalid(__LINE__);
        auto *val = _table(cl->_root->_obj)->GetRawSlot(k);
        if(!val) return invalid(__LINE__);
        if(roots.insert(cl).second) {
            t.roots.emplace_back(cl, cl->_root);
            if(tables.insert(cl->_root).second) t.witnesses.emplace_back(cl->_root);
        }
        auto id = std::make_pair(cl->_root, _string(k));
        auto found = globals.find(id);
        if(found != globals.end()) return found->second;
        if(absent.insert(_string(k)).second) {
            t.inputs.emplace_back(Input::Absent, -1, 0, Value(), k);
            machine.addInputStep((int)t.inputs.size() - 1);
        }
        Value result = input(Input::Global, -1, 0, *val, k, cl);
        return globals[id] = result;
    }
    if(tag == OT_TABLE) {
        auto &obj = objects[self.object];
        auto it = obj.entries.find(_string(k));
        if(it != obj.entries.end()) return it->second;
        if(obj.fresh) return invalid(__LINE__);
        auto *val = _table(obj.sample)->GetRawSlot(k);
        if(!val) return invalid(__LINE__);
        return obj.entries[_string(k)] = input(Input::Table, self.object, 0, *val, k);
    }
    if(self.numeric() || tag == OT_ARRAY) {
        auto *dd = _table(tag == OT_ARRAY ? ss->_array_default_delegate : ss->_number_default_delegate);
        auto *val = dd->GetRawSlot(k);
        if(!val) return invalid(__LINE__);
        auto id = std::make_pair(tag == OT_ARRAY, _string(k));
        auto found = delegates.find(id);
        if(found != delegates.end()) return found->second;
        return delegates[id] = input(Input::Delegate, -1, tag == OT_ARRAY, *val, k);
    }
    return invalid(__LINE__);
}

bool Builder::set(Value self, Value key, Value value, bool add)
{
    if(self.object < 0 || value.original >= 0 || !key.literalKey || sq_type(key.sample) != OT_STRING)
        return reject(__LINE__);
    auto &obj = objects[self.object];
    if(sq_type(self.sample) == OT_TABLE && obj.fresh) {
        auto *name = _string(key.sample);
        if(add == bool(obj.entries.count(name))) return reject(__LINE__);
        if(add) obj.order.push_back(name);
        obj.entries[name] = value;
        return true;
    }
    if(!obj.cls || add) return reject(__LINE__);
    auto *member = obj.cls->_members->GetRawSlot(key.sample);
    if(!member || !_isfield(*member)) return reject(__LINE__);
    const int n = _member_idx(*member);
    obj.fields[n] = value;
    obj.written.insert(n);
    return true;
}

Value Builder::arithmetic(int op, Value a, Value b, int top, int depth)
{
    if(a.original >= 0 || b.original >= 0) return invalid(__LINE__);
    if(sq_type(a.sample) == OT_INTEGER && sq_type(b.sample) == OT_INTEGER) {
        auto x = _integer(a.sample), y = _integer(b.sample);
        Value r;
        IntOp iop;
        switch(op) {
        case '+':
            iop = IOP_ADD;
            r = integer((SQUnsignedInteger)x + (SQUnsignedInteger)y);
            break;
        case '-':
            iop = IOP_SUB;
            r = integer((SQUnsignedInteger)x - (SQUnsignedInteger)y);
            break;
        case '*':
            iop = IOP_MUL;
            r = integer((SQUnsignedInteger)x * (SQUnsignedInteger)y);
            break;
        case '/':
            if(!y || (y == -1 && x == std::numeric_limits<SQInteger>::min())) return invalid(__LINE__);
            iop = IOP_DIV;
            r = integer(x / y);
            break;
        case '%':
            if(!y || (y == -1 && x == std::numeric_limits<SQInteger>::min())) return invalid(__LINE__);
            iop = IOP_MOD;
            r = integer(x % y);
            break;
        default: return invalid(__LINE__);
        }
        if(a.cell >= 0 || b.cell >= 0) machine.recordInt(r, iop, machine.intSlot(a), machine.intSlot(b));
        return r;
    }
    if(a.numeric() && b.numeric()) {
        double x = a.number(), y = b.number();
        Value r;
        SQOpcode opcode;
        switch(op) {
        case '+':
            opcode = _OP_ADD;
            r = floating(x + y);
            break;
        case '-':
            opcode = _OP_SUB;
            r = floating(x - y);
            break;
        case '*':
            opcode = _OP_MUL;
            r = floating(x * y);
            break;
        case '/':
            opcode = _OP_DIV;
            r = floating(x / y);
            break;
        default: return invalid(__LINE__);
        }
        if(a.cell >= 0 || b.cell >= 0) {
            machine.recordFloat(r, opcode, machine.floatSlot(a), machine.floatSlot(b));
        }
        return r;
    }
    if(sq_type(a.sample) != OT_INSTANCE || sq_type(b.sample) == OT_STRING || top + 2 >= MaxSlots)
        return invalid(__LINE__);
    if(op == '%') return invalid(__LINE__);
    auto mm = op == '+' ? MT_ADD : op == '-' ? MT_SUB : op == '*' ? MT_MUL : op == '/' ? MT_DIV : MT_UNM;
    const auto &fn = objects[a.object].cls->_metamethods[mm];
    if(sq_type(fn) != OT_CLOSURE) return invalid(__LINE__);
    int count = mm == MT_UNM ? 1 : 2;
    slots[top] = a;
    if(count == 2) slots[top + 1] = b;
    t.temp = fn;
    t.modifiesTemp = true;
    ++metaDepth;
    Value r;
    if(!evaluate(_closure(fn), -1, top, count, top + count, depth + 1, r)) return {};
    --metaDepth;
    for(int i = 0; i < count; ++i) slots[top + i] = Value();
    return r;
}

Value Builder::bitwise(SQUnsignedInteger op, Value a, Value b)
{
    if(a.original >= 0 || b.original >= 0 || sq_type(a.sample) != OT_INTEGER || sq_type(b.sample) != OT_INTEGER)
        return invalid(__LINE__);
    SQInteger left = _integer(a.sample), right = _integer(b.sample);
    const SQUnsignedInteger shift = (SQUnsignedInteger)right & 63u;
    SQInteger res = 0;
    IntOp iop;
    switch(op) {
    case BW_AND:
        iop = IOP_AND;
        res = left & right;
        break;
    case BW_OR:
        iop = IOP_OR;
        res = left | right;
        break;
    case BW_XOR:
        iop = IOP_XOR;
        res = left ^ right;
        break;
    case BW_SHIFTL:
        iop = IOP_SHL;
        res = (SQInteger)((SQUnsignedInteger)left << shift);
        break;
    case BW_SHIFTR:
        iop = IOP_SHR;
        res = left >> shift;
        break;
    case BW_USHIFTR:
        iop = IOP_USHR;
        res = (SQInteger)((SQUnsignedInteger)left >> shift);
        break;
    default: return invalid(__LINE__);
    }
    Value r = integer(res);
    if(a.cell >= 0 || b.cell >= 0) machine.recordInt(r, iop, machine.intSlot(a), machine.intSlot(b));
    return r;
}

Value Builder::compare(int op, Value a, Value b)
{
    if(a.original >= 0 || b.original >= 0 || !comparison(op)) return invalid(__LINE__);
    int c;
    if(sq_type(a.sample) == OT_INTEGER && sq_type(b.sample) == OT_INTEGER) {
        SQInteger x = _integer(a.sample), y = _integer(b.sample);
        c = x == y ? 0 : x < y ? -1 : 1;
        int expected = op == CMP_3W ? c
                       : (op == Equal ? !c : op == CMP_L ? c < 0 : op == CMP_LE ? c <= 0 : op == CMP_G ? c > 0 : c >= 0);
        if(a.cell >= 0 || b.cell >= 0) machine.testInt(op, a, b, expected);
        return op == CMP_3W ? integer(c) : boolean(expected != 0);
    } else if(a.numeric() && b.numeric()) {
        int r = machine.testFloat(op | (sq_type(a.sample) == sq_type(b.sample) ? 0 : Mixed), a, b);
        return op == CMP_3W ? integer(r) : boolean(r != 0);
    } else if(op == Equal) {
        if(sq_type(a.sample) != sq_type(b.sample)) return boolean(false);
        // A dynamically selected closure can differ from a fixed method
        // even when both have the same prototype.
        if((a.object >= 0) != (b.object >= 0)) return invalid(__LINE__);
        if(a.object >= 0) {
            if(a.object != b.object && !objects[a.object].fresh && !objects[b.object].fresh)
                identities.insert(std::minmax(a.object, b.object));
            return boolean(a.object == b.object);
        }
        if(sq_type(a.sample) == OT_STRING)
            return boolean(_string(a.sample)->_len == _string(b.sample)->_len &&
                           !memcmp(_stringval(a.sample), _stringval(b.sample), sq_rsl(_string(a.sample)->_len)));
        return boolean(_rawval(a.sample) == _rawval(b.sample));
    } else if(sq_type(a.sample) == OT_NULL || sq_type(b.sample) == OT_NULL) {
        c = sq_type(a.sample) == sq_type(b.sample) ? 0 : sq_type(a.sample) == OT_NULL ? -1 : 1;
    } else
        return invalid(__LINE__);
    if(op == CMP_3W) return integer(c);
    return boolean(op == Equal ? !c : op == CMP_L ? c < 0 : op == CMP_LE ? c <= 0 : op == CMP_G ? c > 0 : c >= 0);
}

bool Builder::truth(Value x)
{
    if(x.original >= 0) return reject(__LINE__);
    switch(sq_type(x.sample)) {
    case OT_NULL: return false;
    case OT_BOOL: return _integer(x.sample) != 0;
    case OT_INTEGER: {
        bool res = _integer(x.sample) != 0;
        if(x.cell >= 0) machine.guardIntTruth(x, res);
        return res;
    }
    case OT_FLOAT: return !machine.testFloat(Equal, x, floating(0));
    default: return true;
    }
}

bool Builder::native(SQNativeClosure *fn, int base, int count, int top, Value &ret)
{
    if(fn->_env || fn->_noutervalues || count < 1 || base + count + 1 >= MaxSlots ||
       (fn->_nparamscheck > 0 && fn->_nparamscheck != count) ||
       (fn->_nparamscheck < 0 && fn->_nparamscheck < -count))
        return reject(__LINE__);
    Value *arg = &slots[base];
    Binding binding{fn, fn->_function, fn->_leaf, fn->_leaf_context, fn->_nparamscheck, {}};
    for(SQUnsignedInteger i = 0; i < fn->_typecheck.size(); ++i) {
        auto mask = fn->_typecheck[i];
        if(i < (SQUnsignedInteger)count && mask != -1 && !(mask & sq_type(arg[i].sample)))
            return reject(__LINE__);
        binding.masks.push_back(mask);
    }
    if(std::none_of(t.bindings.begin(), t.bindings.end(), [&](const Binding &b) { return b.callee == fn; }))
        t.bindings.push_back(std::move(binding));
    if(count == 1 && sq_type(arg[0].sample) == OT_ARRAY && sq_nativeclosure_is_default_len(fn)) {
        auto &obj = objects[arg[0].object];
        ret = integer(obj.fresh ? obj.fields.size() : _array(obj.sample)->Size());
        if(!obj.fresh) {
            t.inputs.emplace_back(Input::Length, arg[0].object, 0, ret);
            machine.addInputStep((int)t.inputs.size() - 1);
        }
        return true;
    }
    t.nativeDepth = std::max(t.nativeDepth, metaDepth + 1);
    if(fn->_function == sq_native_base_assert()) {
        if(count < 2 || fn->_leaf || !truth(arg[1])) return reject(__LINE__);
        // assert returns zero values. LeaveFrame still clears its top slot.
        for(int n = base + count; n >= top; --n) slots[n] = Value();
        return true;
    }
    if(fn->_function == sq_native_number_tofloat() || fn->_function == sq_native_number_tointeger()) {
        if(count != 1 || !arg[0].numeric() || fn->_leaf) return reject(__LINE__);
        if(fn->_function == sq_native_number_tofloat()) {
            if(sq_type(arg[0].sample) == OT_FLOAT)
                ret = arg[0];
            else if(arg[0].cell >= 0) {
                ret = floating((double)_integer(arg[0].sample));
                ret.cell = machine.floatSlot(arg[0]);
            } else {
                ret = floating(arg[0].number());
            }
        } else if(sq_type(arg[0].sample) == OT_INTEGER) {
            ret = arg[0];
        } else {
            auto x = arg[0].number();
            const double low = (double)std::numeric_limits<SQInteger>::min();
            if(!(x >= low && x < -low)) return reject(__LINE__);
            machine.testFloat(Identical, arg[0], floating(x));
            ret = integer((SQInteger)x);
        }
    } else {
        for(int i = 1; i < count; ++i)
            if(!arg[i].numeric()) return reject(__LINE__);
        const auto *spec = sqjit_math_spec(fn);
        if(spec) {
            if(count != spec->nargs + 1 ||
               (fn->_leaf && !sq_stdmath_leaf_matches(fn->_leaf, fn->_leaf_context, spec)))
                return reject(__LINE__);
            ret = spec->nargs == 1 ? machine.invoke(spec->unary, arg[1])
                                   : machine.invoke(spec->binary, arg[1], arg[2]);
        } else {
            if(fn->_leaf || count < 2) return reject(__LINE__);
            int kind = sq_stdmath_extra_kind(fn->_function);
            bool ints = true;
            for(int i = 1; i < count; ++i) ints &= sq_type(arg[i].sample) == OT_INTEGER;
            if(kind == 1 && count == 2) {
                if(ints) {
                    SQInteger x = _integer(arg[1].sample);
                    ret = integer(x < 0 ? 0 - (SQUnsignedInteger)x : x);
                    if(arg[1].cell >= 0) machine.recordInt(ret, IOP_ABS, machine.intSlot(arg[1]));
                } else
                    ret = machine.invoke((double (*)(double))std::fabs, arg[1]);
            } else if((kind == 2 || kind == 3) && count >= 3) {
                ret = arg[1];
                for(int i = 2; i < count; ++i) {
                    if(ints) {
                        SQInteger rv = _integer(ret.sample), av = _integer(arg[i].sample);
                        bool pickA = kind == 2 ? av < rv : av > rv;
                        Value next = integer(pickA ? av : rv);
                        if(ret.cell >= 0 || arg[i].cell >= 0)
                            machine.recordInt(next, kind == 2 ? IOP_MIN : IOP_MAX, machine.intSlot(ret),
                                              machine.intSlot(arg[i]));
                        ret = next;
                    } else
                        ret = machine.invoke(kind == 2 ? minimum : maximum, ret, arg[i]);
                }
            } else if((kind == 4 || kind == 5) && count == 4) {
                if(kind == 4 && ints) {
                    auto x = _integer(arg[1].sample), lo = _integer(arg[2].sample), hi = _integer(arg[3].sample);
                    // math_clamp tests the lower bound first, even if lo > hi.
                    machine.testInt(CMP_L, arg[1], arg[2], x < lo);
                    if(x < lo) ret = arg[2];
                    else {
                        ret = integer(x > hi ? hi : x);
                        if(arg[1].cell >= 0 || arg[3].cell >= 0)
                            machine.recordInt(ret, IOP_MIN, machine.intSlot(arg[1]), machine.intSlot(arg[3]));
                    }
                } else
                    ret = machine.invoke(kind == 4 ? clampNumber : interpolate, arg[1], arg[2], arg[3]);
            } else if((kind == 6 || kind == 7) && count == 2) {
                constexpr double pi = 3.14159265358979323846;
                ret = arithmetic('*', arg[1], floating(kind == 6 ? pi / 180.0 : 180.0 / pi), top, 0);
            } else if(kind == 8 && count == 2)
                ret = machine.invoke((double (*)(double))std::tanh, arg[1]);
            else if((kind == 10 || kind == 11) && count == 2)
                ret = boolean(truth(machine.invoke(kind == 10 ? finiteNumber : nanNumber, arg[1])));
            else if(kind == 9 && count == 3)
                ret = machine.invoke((double (*)(double, double))std::hypot, arg[1], arg[2]);
            else
                return reject(__LINE__);
        }
    }
    if(!fn->_leaf) {
        t.extent = std::max(t.extent, base + count + 1);
        slots[base + count] = ret;
        for(int n = base + count + 1; n >= top; --n) slots[n] = Value();
    }
    return true;
}

bool Builder::evaluate(SQClosure *cl, int clObj, int base, int nargs, int parent, int depth, Value &ret, int inherited)
{
    auto *p = cl->_function;
    if(!p || cl->_env || p->_bgenerator || p->_varparams || p->_sharedstate != ss || depth > MaxDepth ||
       nargs < 1 || nargs > p->_nparameters || p->_stacksize > MAX_FUNC_STACKSIZE ||
       p->_nparameters > p->_stacksize || p->_nparameters - nargs > p->_ndefaultparams ||
       base + p->_stacksize >= MaxSlots || p->_ninstructions <= 0 || p->_ninstructions > MaxOps)
        return reject(__LINE__);
    if(depth > maxDepth) maxDepth = depth;
    if(checked.insert(p).second) {
        SQBytecodeAnalysis analysis;
        if(!analysis.Build(p->_instructions, p->_ninstructions, p->_stacksize)) return reject(__LINE__);
    }
    if(clObj < 0) {
        witness(SQObjectPtr(cl));
        if(std::find(t.closures.begin(), t.closures.end(), cl) == t.closures.end()) t.closures.push_back(cl);
    } else {
        witness(SQObjectPtr(p));
    }
    int top = std::max(inherited, base + (int)p->_stacksize);
    t.extent = std::max(t.extent, top);
    t.nativeDepth = std::max(t.nativeDepth, metaDepth);
    Value *s = &slots[base];
    for(int i = nargs; i < p->_nparameters; ++i) {
        if(clObj >= 0) return reject(__LINE__);
        auto &x = cl->_defaultparams[i + p->_ndefaultparams - p->_nparameters];
        if(ISREFCOUNTED(sq_type(x))) return reject(__LINE__);
        s[i] = x;
    }
    auto literal = [&](int n) -> Value {
        if(n < 0 || n >= p->_nliterals) return invalid(__LINE__);
        auto &x = p->_literals[n];
        if(ISREFCOUNTED(sq_type(x)) && sq_type(x) != OT_STRING) return invalid(__LINE__);
        Value v = x;
        v.literalKey = sq_type(x) == OT_STRING;
        return v;
    };
    for(int ip = 0; valid && ip >= 0 && ip < p->_ninstructions;) {
        current = p;
        pc = ip;
        if(++t.operations > MaxOps || objects.size() > MaxObjects || t.inputs.size() > MaxInputs ||
           identities.size() > MaxAliases)
            return reject(__LINE__);
        const auto &ins = p->_instructions[ip++];
        int op = ins.op, d = ins._arg0, a = ins._arg1, b = ins._arg2, c = ins._arg3;
        switch(op) {
        case _OP_LINE: break;
        case _OP_MOVE: s[d] = s[a]; break;
        case _OP_DMOVE:
            s[d] = s[a];
            s[b] = s[c];
            break;
        case _OP_LOAD: s[d] = literal(a); break;
        case _OP_DLOAD:
            s[d] = literal(a);
            s[b] = literal(c);
            break;
        case _OP_LOADINT: s[d] = integer(a); break;
        case _OP_LOADBOOL: s[d] = boolean(a != 0); break;
        case _OP_LOADNULLS:
            for(int i = 0; i < a; ++i) s[d + i] = Value();
            break;
        case _OP_LOADROOT:
            if(clObj >= 0 || !cl->_root || sq_type(cl->_root->_obj) != OT_TABLE) return reject(__LINE__);
            s[d] = input(Input::Root, -1, 0, cl->_root->_obj, SQObjectPtr(), cl);
            break;
        case _OP_GETOUTER: {
            if(a < 0 || a >= p->_noutervalues || sq_type(cl->_outervalues[a]) != OT_OUTER)
                return reject(__LINE__);
            auto *outer = _outer(cl->_outervalues[a]);
            if(!outer->_valptr) return reject(__LINE__);
            if(outer->_valptr == &outer->_value) {
                int oObj = loadClosedOuter(cl, clObj, a);
                if(oObj < 0) return false;
                auto &obj = objects[oObj];
                auto it = obj.fields.find(0);
                if(it != obj.fields.end()) {
                    s[d] = it->second;
                } else {
                    if(!ISREFCOUNTED(sq_type(outer->_value))) obj.scalarRead.insert(0);
                    s[d] = obj.fields[0] = input(Input::OuterVal, oObj, 0, outer->_value);
                }
                break;
            }
            if(clObj >= 0) return reject(__LINE__);
            auto id = std::make_pair(cl, a);
            auto found = outers.find(id);
            if(found != outers.end()) {
                s[d] = found->second;
                break;
            }
            s[d] = outers[id] = input(Input::Outer, -1, a, *outer->_valptr, SQObjectPtr(), cl);
            break;
        }
        case _OP_SETOUTER: {
            if(s[b].original >= 0 || !s[b].numeric()) return reject(__LINE__);
            int oObj = loadClosedOuter(cl, clObj, a);
            if(oObj < 0) return false;
            auto &obj = objects[oObj];
            obj.fields[0] = s[b];
            obj.written.insert(0);
            if(d != 255) s[d] = s[b];
            break;
        }
        case _OP_GETK:
        case _OP_GET:
        case _OP_PREPCALL:
        case _OP_PREPCALLK: {
            int receiver = op == _OP_GET ? a : b;
            Value self = s[receiver];
            Value k = op == _OP_GET ? s[b] : op == _OP_PREPCALL ? s[a] : literal(a);
            if(op == _OP_PREPCALLK && sq_type(self.sample) == OT_ARRAY && sq_type(k.sample) == OT_STRING &&
               _string(k.sample) == _string(ss->_array_len_key)) {
                s[c] = self;
                s[d] = ss->_array_len_closure;
                witness(s[d].sample);
                break;
            }
            Value r = get(cl, clObj, self, k, receiver == 0);
            if(!valid) return false;
            if((op == _OP_GETK || op == _OP_PREPCALLK) && sq_type(k.sample) == OT_STRING) {
                if(auto *site = p->MemberCacheAt(pc)) {
                    bool inst = sq_type(self.sample) == OT_INSTANCE;
                    SQClass *cls = inst                               ? objects[self.object].cls
                                   : sq_type(self.sample) == OT_CLASS ? _class(self.sample)
                                                                      : nullptr;
                    if(cls) {
                        if(auto *m = cls->_members->GetRawSlot(k.sample)) {
                            int kind =
                                _isfield(*m)
                                    ? (inst ? SQ_MEMBER_CACHE_INSTANCE_FIELD : SQ_MEMBER_CACHE_CLASS_FIELD)
                                    : (inst ? SQ_MEMBER_CACHE_INSTANCE_METHOD : SQ_MEMBER_CACHE_CLASS_METHOD);
                            cacheEffects[site] = {site, cls, kind, (int)_member_idx(*m)};
                        }
                    } else
                        cacheEffects[site] = {site, nullptr, 0, -1};
                }
            }
            if(op == _OP_PREPCALLK || op == _OP_PREPCALL) s[c] = self;
            t.temp = s[d];
            t.modifiesTemp = true;
            s[d] = r;
            break;
        }
        case _OP_SET:
        case _OP_NEWSLOT:
            if(!set(s[a], s[b], s[c], op == _OP_NEWSLOT)) return false;
            if(d != 255) s[d] = s[c];
            break;
        case _OP_COMPARITH:
        case _OP_INC:
        case _OP_PINC: {
            bool compound = op == _OP_COMPARITH;
            Value self = s[compound ? (unsigned)a >> 16 : a];
            Value left = get(cl, clObj, self, s[b], false);
            Value rhs = compound ? s[a & 65535] : integer((int8_t)c);
            int token = compound ? c : '+';
            if(token != '+' && token != '-' && token != '*' && token != '/' && token != '%')
                return reject(__LINE__);
            Value v = arithmetic(token, left, rhs, top, depth);
            if(sq_type(left.sample) == OT_INSTANCE) t.temp = s[d];
            if(!valid || !set(self, s[b], v, false)) return false;
            if(d != 255) s[d] = op == _OP_PINC ? left : v;
            break;
        }
        case _OP_INCL:
        case _OP_PINCL: {
            Value old = s[a];
            if(!old.numeric() || (op == _OP_PINCL && (a == d || d >= p->_stacksize))) return reject(__LINE__);
            s[a] = arithmetic('+', old, integer((int8_t)c), top, depth);
            if(op == _OP_PINCL) s[d] = old;
            break;
        }
        case _OP_NEWOBJ: {
            if((c != NOT_TABLE && c != NOT_ARRAY) || a < 0 || a > MaxOps) return reject(__LINE__);
            Value v;
            v.sample._type = c == NOT_TABLE ? OT_TABLE : OT_ARRAY;
            v.object = (int)objects.size();
            objects.emplace_back(v.sample, nullptr, true);
            objects.back().capacity = a;
            s[d] = v;
            break;
        }
        case _OP_APPENDARRAY: {
            if(sq_type(s[d].sample) != OT_ARRAY || !objects[s[d].object].fresh) return reject(__LINE__);
            auto &f = objects[s[d].object].fields;
            if(b != AAT_STACK && b != AAT_LITERAL && b != AAT_INT && b != AAT_BOOL) return reject(__LINE__);
            f[(int)f.size()] = b == AAT_STACK     ? s[a]
                               : b == AAT_LITERAL ? literal(a)
                               : b == AAT_INT     ? integer(a)
                                                  : boolean(a != 0);
            break;
        }
        case _OP_CALL:
        case _OP_TAILCALL: {
            Value target = s[a], r;
            if(!c || b + c > p->_stacksize) return reject(__LINE__);
            for(int i = 0; i < c; ++i)
                if(s[b + i].original >= 0) return reject(__LINE__);
            if(sq_type(target.sample) == OT_CLOSURE) {
                int calleeObj = target.object;
                if(op == _OP_TAILCALL) {
                    for(int i = 0; i < c; ++i) s[i] = s[b + i];
                    return evaluate(_closure(target.sample), calleeObj, base, c, parent, depth + 1, ret, top);
                }
                if(!evaluate(_closure(target.sample), calleeObj, base + b, c, top, depth + 1, r)) return false;
            } else if(sq_type(target.sample) == OT_CLASS) {
                SQClass *cls = _class(target.sample);
                if(!cls->_locked || cls->_udsize || !cls->_all_scalar_defaults) return reject(__LINE__);
                r.sample._type = OT_INSTANCE;
                r.object = (int)objects.size();
                objects.emplace_back(r.sample, cls, true);
                hasInstance = true;
                if(d != 255) s[d] = r;
                SQObjectPtr ctor;
                if(cls->GetConstructor(ctor)) {
                    if(sq_type(ctor) != OT_CLOSURE) return reject(__LINE__);
                    s[b] = r;
                    Value ignored;
                    if(!evaluate(_closure(ctor), -1, base + b, c, top, depth + 1, ignored)) return false;
                }
                break;
            } else if(sq_type(target.sample) == OT_NATIVECLOSURE) {
                if(!native(_nativeclosure(target.sample), base + b, c, top, r)) return false;
            } else
                return reject(__LINE__);
            if(d != 255) s[d] = r;
            break;
        }
        case _OP_ADD:
        case _OP_SUB:
        case _OP_MUL:
        case _OP_DIV:
        case _OP_MOD: {
            bool meta = sq_type(s[b].sample) == OT_INSTANCE;
            Value r = arithmetic(op == _OP_ADD   ? '+'
                                 : op == _OP_SUB ? '-'
                                 : op == _OP_MUL ? '*'
                                 : op == _OP_DIV ? '/'
                                                 : '%',
                                 s[b], s[a], top, depth);
            if(meta) t.temp = s[d];
            s[d] = r;
            break;
        }
        case _OP_BITW:
            s[d] = bitwise((SQUnsignedInteger)c, s[b], s[a]);
            break;
        case _OP_BWNOT: {
            const Value source = s[a];
            if(source.original >= 0 || sq_type(source.sample) != OT_INTEGER) return reject(__LINE__);
            s[d] = integer(~_integer(source.sample));
            if(source.cell >= 0) machine.recordInt(s[d], IOP_BWNOT, machine.intSlot(source));
            break;
        }
        case _OP_NEG:
            if(s[a].original >= 0) return reject(__LINE__);
            if(sq_type(s[a].sample) == OT_FLOAT)
                s[d] = machine.invoke(negate, s[a]);
            else if(sq_type(s[a].sample) == OT_INTEGER) {
                const Value source = s[a];
                s[d] = integer(0 - (SQUnsignedInteger)_integer(source.sample));
                if(source.cell >= 0) machine.recordInt(s[d], IOP_NEG, machine.intSlot(source));
            } else {
                Value r = arithmetic('~', s[a], Value(), top, depth);
                t.temp = s[d];
                s[d] = r;
            }
            break;
        case _OP_INSTANCEOF: {
            if(sq_type(s[a].sample) != OT_CLASS || s[b].original >= 0) return reject(__LINE__);
            SQClass *cls = sq_type(s[b].sample) == OT_INSTANCE ? objects[s[b].object].cls : nullptr;
            while(cls && cls != _class(s[a].sample)) cls = cls->_base;
            s[d] = boolean(cls != nullptr);
            break;
        }
        case _OP_TYPEOF:
            if(!s[a].numeric()) return reject(__LINE__);
            s[d] = (*ss->_types)[sq_type(s[a].sample) == OT_INTEGER ? 0 : 1];
            break;
        case _OP_EQ:
        case _OP_NE: {
            Value r = compare(Equal, s[b], c ? literal(a) : s[a]);
            if(!valid) return false;
            s[d] = op == _OP_EQ ? r : boolean(!truth(r));
            break;
        }
        case _OP_CMP:
        case _OP_JCMP: {
            if(c > CMP_3W) return reject(__LINE__);
            Value r = compare(c, s[b], s[op == _OP_JCMP ? d : a]);
            if(op == _OP_CMP)
                s[d] = r;
            else {
                if(c == CMP_3W || sq_type(s[b].sample) != OT_INTEGER || sq_type(s[d].sample) != OT_INTEGER ||
                   !t.modifiesTemp || t.temp.original >= 0 || ISREFCOUNTED(sq_type(t.temp.sample))) {
                    t.temp = r;
                    t.modifiesTemp = true;
                }
                if(!truth(r)) ip += a;
            }
            break;
        }
        case _OP_JMP: ip += a; break;
        case _OP_JZ:
            if(!truth(s[d])) ip += a;
            break;
        case _OP_AND:
        case _OP_OR:
            if(truth(s[b]) == (op == _OP_OR)) {
                s[d] = s[b];
                ip += a;
            }
            break;
        case _OP_NOT: s[d] = boolean(!truth(s[a])); break;
        case _OP_FOREACH: {
            if(sq_type(s[d].sample) != OT_ARRAY || b + 2 >= p->_stacksize ||
               (sq_type(s[b + 2].sample) != OT_NULL && sq_type(s[b + 2].sample) != OT_INTEGER))
                return reject(__LINE__);
            auto &obj = objects[s[d].object];
            SQInteger n = sq_type(s[b + 2].sample) == OT_NULL ? 0 : _integer(s[b + 2].sample);
            SQInteger length = obj.fresh ? (SQInteger)obj.fields.size() : _array(obj.sample)->Size();
            if(n < 0 || s[b + 2].original >= 0 || s[b + 2].cell >= 0) return reject(__LINE__);
            if(n >= length) {
                if(!obj.fresh) {
                    t.inputs.emplace_back(Input::Length, s[d].object, 0, integer(length));
                    machine.addInputStep((int)t.inputs.size() - 1);
                }
                ip += a;
            } else {
                Value x = get(cl, clObj, s[d], integer(n), false);
                s[b] = integer(n);
                s[b + 1] = x;
                s[b + 2] = integer(n + 1);
                ++ip;
            }
            break;
        }
        case _OP_RETURN:
            ret = d == 255 ? Value() : s[a];
            if(ret.original >= 0) return reject(__LINE__);
            for(int n = top; n >= parent; --n) slots[n] = Value();
            return true;
        default: return reject(__LINE__);
        }
    }
    return reject(__LINE__);
}

bool Builder::escape(Value v, int depth)
{
    if(depth > MaxDepth || t.stores.size() > MaxStores) return reject(__LINE__);
    if(v.object < 0 || !escapes.insert(v.object).second) return true;
    const auto &obj = objects[v.object];
    if(!obj.fresh) return true;
    t.create.push_back(v.object);
    if(!obj.cls) {
        if(sq_type(obj.sample) != OT_TABLE) return reject(__LINE__);
        t.tableSizes[v.object] = obj.capacity;
        for(auto *key : obj.order) {
            Value value = obj.entries.at(key);
            if(!escape(value, depth + 1)) return false;
            t.keys.emplace_back(key);
            t.stores.push_back({v.object, -(int)t.keys.size(), value, false});
        }
        return true;
    }
    for(int n : obj.written) {
        Value value = obj.fields.at(n);
        if(!escape(value, depth + 1)) return false;
        t.stores.push_back({v.object, n, value, false});
    }
    return true;
}

bool Builder::build(SQClosure *cl, SQObjectPtr *stack)
{
    auto *p = cl->_function;
    t.entry = cl;
    t.epoch = ss->_jit_class_epoch;
    t.slots = p->_nparameters;
    t.allowTableReceiver = sq_type(stack[0]) == OT_TABLE;
    entryArgs.resize(t.slots);
    for(int i = 0; i < t.slots; ++i) entryArgs[i] = slots[i] = input(Input::Stack, -1, i, stack[i]);
    if(!valid || !evaluate(cl, -1, 0, t.slots, MaxSlots, 0, t.result) || !valid || t.operations < 24) return false;
    if(t.allowTableReceiver && !hasInstance && maxDepth < 1) return false;
    for(auto &kv : cacheEffects) t.caches.push_back(kv.second);
    t.refs.resize(objects.size());
    t.shapes.resize(objects.size(), nullptr);
    t.protos.resize(objects.size(), nullptr);
    for(int i = 0; i < (int)objects.size(); ++i) {
        const auto &obj = objects[i];
        t.shapes[i] = obj.cls;
        t.protos[i] = obj.proto;
        if(obj.fresh) continue;
        if(obj.written.empty()) continue;
        t.mutated.push_back(i);
        const SQObjectType otype = sq_type(obj.sample);
        for(auto &pair : external) {
            int j = pair.second;
            if(i != j && sq_type(objects[j].sample) == otype && obj.cls == objects[j].cls)
                identities.insert(std::minmax(i, j));
        }
        if(identities.size() > MaxAliases) return reject(__LINE__);
        bool isOuter = otype == OT_OUTER;
        t.writesOuter |= isOuter;
        for(int n : obj.written) {
            Value v = obj.fields.at(n);
            if(!escape(v)) return false;
            t.stores.push_back({i, n, v, isOuter});
        }
    }
    t.distinct.assign(identities.begin(), identities.end());
    for(auto pair : t.distinct) machine.addDistinct(pair.first, pair.second);
    if(!escape(t.result) || (t.modifiesTemp && !escape(t.temp))) return false;
    for(int n = 0; n <= t.extent && n < t.limit; ++n) {
        auto v = slots[n];
        if(v.original == n) continue;
        if(n < t.slots && entryArgs[n].cell == v.cell && entryArgs[n].object == v.object &&
           sq_type(v.sample) == sq_type(stack[n]) && _rawval(v.sample) == _rawval(stack[n]) && v.original < 0)
            continue;
        if(!escape(v)) return false;
        t.scratch.push_back({-1, n, v, false});
    }
    if(t.stores.size() > MaxStores) return reject(__LINE__);
    std::vector<int> uses(objects.size());
    auto use = [&](Value v) {
        if(v.object >= 0) ++uses[v.object];
    };
    use(t.result);
    if(t.modifiesTemp) use(t.temp);
    for(auto &s : t.scratch) use(s.value);
    for(auto &s : t.stores) use(s.value);
    std::set<int> reuse;
    for(auto &s : t.stores) {
        int id = s.value.object;
        if(s.isOuter || id < 0 || !objects[id].fresh || !objects[id].cls || uses[id] != 1 || objects[s.base].fresh)
            continue;
        auto *cls = objects[id].cls;
        auto &fields = objects[id].fields;
        if(fields.size() != cls->_defaultvalues.size() || objects[id].written.size() != fields.size()) continue;
        bool plain = true;
        for(auto &f : fields)
            if(ISREFCOUNTED(sq_type(f.second.sample)) || f.second.original >= 0) plain = false;
        for(auto &in : t.inputs) {
            if(in.source != Input::Field || in.base != s.base || in.index != s.index) continue;
            int prior = in.value.object;
            if(prior >= 0 && (uses[prior] || !objects[prior].written.empty())) plain = false;
        }
        if(!plain) continue;
        reuse.insert(id);
        t.recycle.push_back({s.base, s.index, id, cls});
    }
    for(int id : t.create)
        if(!reuse.count(id)) t.allocate.push_back(id);
    t.allPlainProvenScalar = true;
    for(auto &s : t.stores) {
        if(reuse.count(s.value.object)) continue;
        if(s.index >= 0 && !ISREFCOUNTED(sq_type(s.value.sample)) && s.value.original < 0 &&
           (!objects[s.base].fresh || reuse.count(s.base))) {
            bool proven = !objects[s.base].fresh && objects[s.base].scalarRead.count(s.index) != 0;
            if(!proven) t.allPlainProvenScalar = false;
            t.plain.push_back({s.base, s.index, s.value.cell, s.value.sample, s.isOuter, proven});
        } else {
            t.retained.push_back(s);
        }
    }
    t.fastScalar = t.create.empty() && t.retained.empty();
    if(t.allowTableReceiver && !t.fastScalar) return false;
    t.drops.reserve(t.extent + 2 + t.stores.size() + 128);
    t.pins.resize(t.mutated.size() + t.create.size() + t.scratch.size() + t.stores.size() + 2);
    for(auto &s : t.stores) machine.publish(s.value);
    for(auto &s : t.scratch) machine.publish(s.value);
    if(t.modifiesTemp) machine.publish(t.temp);
    machine.publish(t.result);
    machine.lower();
    if(t.plain.size() >= 8) {
        if(!t.allPlainProvenScalar) {
            Fields check(t);
            check.check(t);
            if(!check.install(t.checkFields)) return false;
        }
        Fields write(t);
        write.write(t);
        if(!write.install(t.writeFields)) return false;
    }
    if(!machine.install(t.body)) return false;
    if(sqjit_context(ss).trace)
        scprintf(
            _SC("[sqjit] trace built %s/%d ops=%d inputs=%d checks=%d objects=%d escapes=%d live=%d bytes=%d fp=%d fast=%d\n"),
            sqjit_diag_proto_name(p), (int)p->_ninstructions, t.operations, (int)t.inputs.size(),
            (int)machine.misses.size(), (int)objects.size(), (int)t.create.size(), t.limit,
            (int)machine.codeSize(), (int)t.usesFP, (int)t.fastScalar);
    return true;
}
