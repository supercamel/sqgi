// A captured helper can return a temporary table whose only observable
// effects are reads of its own fields. Keep the original PCs and branch
// offsets in a private copy. The VM always retains the original program.
struct SQJitRecord {
    struct Field {
        SQString *key;
        SQInstruction value;
    };
    std::vector<Field> fields;

    const SQInstruction *find(SQString *key) const {
        for(const auto &field : fields) {
            if(field.key->_len == key->_len &&
               !std::memcmp(field.key->_val, key->_val, key->_len * sizeof(SQChar)))
                return &field.value;
        }
        return nullptr;
    }

    static SQString *keyAt(SQFunctionProto *p, SQInteger index) {
        if(index < 0 || index >= p->_nliterals || sq_type(p->_literals[index]) != OT_STRING)
            return nullptr;
        return _string(p->_literals[index]);
    }

    // Only literal constructors with distinct constant keys, parameters
    // and side-effect-free defaults. Empty containers must stay unread.
    bool constructor(SQFunctionProto *fn, const SQInstruction &call) {
        if(fn->_nparameters != call._arg3 || fn->_noutervalues || fn->_ndefaultparams ||
           fn->_varparams || fn->_bgenerator || fn->_ninstructions < 4 || fn->_ninstructions > 96 ||
           fn->_stacksize > 128 || fn->_stacksize <= fn->_nparameters) return false;
        auto *code = fn->_instructions;
        const int result = fn->_nparameters;
        const auto &ret = code[fn->_ninstructions-1];
        if(code->op != _OP_NEWOBJ || code->_arg3 != NOT_TABLE || code->_arg0 != result ||
           ret.op != _OP_RETURN || ret._arg0 != 1 || ret._arg1 != result) return false;
        for(int ip = 1; ip < fn->_ninstructions-1;) {
            const auto &load = code[ip++];
            auto *key = keyAt(fn, load._arg1);
            if(load.op != _OP_LOAD || load._arg0 != result+1 || !key || find(key)) return false;
            SQInstruction value = code[ip];
            if(value.op != _OP_NEWSLOT) {
                if(value._arg0 != result+2 || value._arg0 >= fn->_stacksize ||
                   !(value.op == _OP_LOADINT || value.op == _OP_LOADBOOL ||
                     (value.op == _OP_LOADNULLS && value._arg1 == 1) ||
                     (value.op == _OP_NEWOBJ && value._arg1 == 0 && value._arg3 == NOT_ARRAY)))
                    return false;
                ++ip;
            }
            if(ip >= fn->_ninstructions-1) return false;
            const auto &put = code[ip++];
            if(put.op != _OP_NEWSLOT || put._arg0 != 255 || put._arg1 != result ||
               put._arg2 != result+1 || put._arg2 >= fn->_stacksize) return false;
            if(value.op == _OP_NEWSLOT) {
                if(!put._arg3 || put._arg3 >= result) return false;
                value = SQInstruction(_OP_MOVE, 0, call._arg2 + put._arg3);
            } else if(put._arg3 != result+2) return false;
            fields.push_back({key, value});
        }
        return !fields.empty() && (SQInteger)fields.size() == code->_arg1;
    }

    bool lower(SQFunctionProto *p, SQClosure *cl, SQObjectPtr &body, SQJitArenaInput &guard) {
        if(p->_nfunctions || p->_nliterals < 0 || p->_nliterals > 512 || p->_noutervalues > 128) return false;
        int site = -1;
        for(int ip = 0; ip < p->_ninstructions; ++ip) {
            const auto &i = p->_instructions[ip];
            if(i.op == _OP_CALL) {
                if(site >= 0 || i._arg0 == 255 || i._arg0 != i._arg1 || !i._arg3 ||
                   i._arg2 <= i._arg0 || i._arg0 < p->_nparameters) return false;
                site = ip;
            }
        }
        if(site <= 0) return false;
        SQBytecodeAnalysis a;
        if(!a.Build(p->_instructions, p->_ninstructions, p->_stacksize)) return false;
        const auto &call = p->_instructions[site];
        const int reg = call._arg0;
        // The call window is clobbered in the VM. No live caller local
        // may depend on those slots after the call.
        for(int r = call._arg2; r < p->_stacksize; ++r)
            if(a.live_in[site+1].test(r)) return false;
        int start = site;
        do {
            if(a.leaders[start]) return false;
            --start;
            if(a.facts[start].reads.test(reg)) return false;
        } while(!a.facts[start].writes.test(reg));
        const auto &get = p->_instructions[start];
        if(get.op != _OP_GETOUTER || get._arg1 < 0 || get._arg1 >= p->_noutervalues) return false;
        const auto &cell = cl->_outervalues[get._arg1];
        if(sq_type(cell) != OT_OUTER || !_outer(cell)->_valptr) return false;
        const auto &value = *_outer(cell)->_valptr;
        if(sq_type(value) != OT_CLOSURE || _closure(value)->_env) return false;
        auto *fn = _closure(value)->_function;
        if(!constructor(fn, call)) return false;

        // All initializations must dominate all reads. No edge may enter
        // the live range from outside, and no back edge can bypass a write.
        int end = site;
        // A register can be dead on one arm of a branch but used again
        // on the other. Inspect the complete suffix, including both arms.
        for(int ip = site+1; ip < p->_ninstructions; ++ip)
            if(a.facts[ip].reads.test(reg)) end = ip;
        if(end == site) return false;
        for(int ip = 0; ip < p->_ninstructions; ++ip) {
            const auto &i = p->_instructions[ip];
            if(i.op == _OP_PUSHTRAP || i.op == _OP_SETOUTER || i.op == _OP_TAILCALL) return false;
            const auto target = a.facts[ip].target;
            if(target > start && target <= end && (ip <= site || ip >= target)) return false;
            if(ip > site && target >= 0 && target <= start && a.live_in[target].test(reg)) return false;
        }
        std::vector<SQInstruction> code(p->_instructions, p->_instructions+p->_ninstructions);
        code[start] = code[site] = SQInstruction(_OP_LINE);
        int slots = p->_stacksize;
        bool reading = false, straight = true;
        for(int ip = site+1; ip <= end; ++ip) {
            auto &i = code[ip];
            if(a.leaders[ip]) straight = false;
            if(a.facts[ip].writes.test(reg)) return false;
            if(!a.facts[ip].reads.test(reg)) continue;
            if(i.op == _OP_NEWSLOT) {
                if(reading || !straight || i._arg0 != 255 || i._arg1 != reg || i._arg2 == reg ||
                   i._arg3 == reg || slots >= 128) return false;
                int pos = ip;
                do {
                    --pos;
                } while(pos > site && !a.facts[pos].writes.test(i._arg2));
                const auto &load = code[pos];
                if(load.op != _OP_LOAD && load.op != _OP_DLOAD) return false;
                const bool second = load.op == _OP_DLOAD && load._arg2 == i._arg2;
                auto *key = keyAt(p, second ? load._arg3 : load._arg1);
                if(!key || find(key)) return false;
                fields.push_back({key, SQInstruction(_OP_MOVE, 0, slots)});
                i = SQInstruction(_OP_MOVE, slots++, i._arg3);
                continue;
            }
            if(i.op != _OP_GETK || i._arg2 != reg) return false;
            reading = true;
            auto *key = keyAt(p, i._arg1);
            const auto *field = key ? find(key) : nullptr;
            if(!field || field->op == _OP_NEWOBJ) return false;
            auto read = *field;
            if(read.op == _OP_MOVE && read._arg1 < p->_stacksize) {
                // Preserve the original argument. Reload an immutable
                // capture if the caller reused its argument register.
                int r = read._arg1;
                for(int j = site+1; j < ip; ++j) if(a.facts[j].writes.test(r)) {
                    int def = site-1;
                    while(def > start && !a.facts[def].writes.test(r)) --def;
                    if(def <= start || code[def].op != _OP_GETOUTER) return false;
                    read = code[def];
                    break;
                }
            }
            read._arg0 = i._arg0;
            i = read;
        }
        if(!reading) return false;
        auto *copy = SQFunctionProto::Create(p->_sharedstate, p->_ninstructions, p->_nliterals,
                                            p->_nparameters, 0, p->_noutervalues, 0, 0, 0);
        if(!copy) return false;
        copy->_stacksize = slots;
        copy->_bgenerator = false;
        copy->_varparams = 0;
        std::copy(code.begin(), code.end(), copy->_instructions);
        std::copy_n(p->_literals, p->_nliterals, copy->_literals);
        body = SQObjectPtr(copy);
        guard = {get._arg1, SQObjectPtr(fn->GetWeakRef(OT_FUNCPROTO)), OT_CLOSURE, 0, SQJitArenaInput::Factory, {}};
        return true;
    }
};
