// Scalarize a fixed private array of callbacks made by one local factory.
// An array element owns one cell per captured local. Storing a fresh closure
// can replace those cells only if nothing can still observe the old closure.
namespace {
struct LocalClosureDesc {
    SQFunctionProto *proto;
    std::vector<SQInteger> capture_slots;
    SQInteger tag_ip;
};

template<class AddLiteral, class Remap>
bool lower_closure_array(SQFunctionProto *p, std::vector<LocalClosureDesc> &descs,
    std::vector<SQInstruction> &code, SQInteger &slots, AddLiteral add_lit, Remap remap)
{
    const auto *ops = p->_instructions;
    const SQInteger count = p->_ninstructions;
    SQInteger make = -1, array = -1, each = -1, length = 0, last_append = -1;
    for(SQInteger ip = 0; ip < count; ++ip) {
        const auto &i = ops[ip];
        if(i.op == _OP_CLOSURE) {
            if(make >= 0 || i._arg1 < 0 || i._arg1 >= p->_nfunctions ||
               sq_type(p->_functions[i._arg1]) != OT_FUNCPROTO) return false;
            make = ip;
        } else if(i.op == _OP_NEWOBJ) {
            if(array >= 0 || i._arg3 != NOT_ARRAY) return false;
            array = ip;
        } else if(i.op == _OP_APPENDARRAY) {
            last_append = ip;
            if(++length > 8) return false;
        } else if(i.op == _OP_FOREACH) {
            if(each >= 0) return false;
            each = ip;
        }
    }
    if(make < 0 || array <= make || last_append <= array || each <= last_append ||
       each+2 >= count) return false;
    const SQInteger factory = ops[make]._arg0, list = ops[array]._arg0;
    const auto &fe = ops[each], &init = ops[each-1], &post = ops[each+1];
    const SQInteger key = fe._arg2, value = key+1, iter = key+2;
    if(factory == list || factory < p->_nparameters || list < p->_nparameters ||
       init.op != _OP_LOADNULLS || init._arg0 != key || init._arg1 != 3 ||
       fe._arg0 != list || post.op != _OP_POSTFOREACH || post._arg0 != list ||
       post._arg2 != key || post._arg1 != fe._arg1) return false;

    // A straight-line initializer followed by a single returned closure.
    // No reference to the parent's locals, this, or the factory frame escapes.
    auto *fp = _funcproto(p->_functions[ops[make]._arg1]);
    if(!closure_factory_supported(fp) || fp->_nparameters < 1 ||
       fp->_nparameters > fp->_stacksize) return false;
    SQInteger create = 0;
    SQSlotSet defined;
    for(SQInteger n = 1; n < fp->_nparameters; ++n) defined.set(n);
    for(; create < fp->_ninstructions && fp->_instructions[create].op != _OP_CLOSURE; ++create) {
        const auto &op = fp->_instructions[create];
        auto f = sq_bytecode_facts(op, create, fp->_stacksize);
        if(f.target >= 0 || !f.fallthrough || (f.reads & ~defined).any()) return false;
        defined |= f.kills;
    }
    if(create+1 >= fp->_ninstructions) return false;
    const auto &child = fp->_instructions[create], &ret = fp->_instructions[create+1];
    if(ret.op != _OP_RETURN || ret._arg0 == 255 || ret._arg1 != child._arg0) return false;
    auto *cp = _funcproto(fp->_functions[child._arg1]);
    if(cp->_noutervalues <= 0 || cp->_noutervalues > 8) return false;
    std::vector<SQInteger> captures;
    for(SQInteger n = 0; n < cp->_noutervalues; ++n) {
        auto src = _integer(cp->_outervalues[n]._src);
        if(src <= 0 || src >= fp->_stacksize || !defined.test(src) || src == child._arg0 ||
           std::find(captures.begin(), captures.end(), src) != captures.end()) return false;
        captures.push_back(src);
    }

    // The only CLOSURE has no outers. Use explicit liveness so a call does
    // not conservatively keep every local alive as a potential open upvalue.
    std::vector<SQInstruction> body(ops, ops+count);
    body[make] = SQInstruction(_OP_LOADINT, factory, 0);
    SQBytecodeAnalysis a;
    if(!a.Build(body.data(), count, slots)) return false;
    const SQInteger exit = a.facts[each].target, back = exit-1;
    if(back <= each+2 || exit >= count || ops[back].op != _OP_JMP ||
       a.facts[back].target != each || back-each > 32) return false;
    for(SQInteger r = key; r <= iter; ++r)
        if(r == list || r == factory || a.live_in[exit].test(r)) return false;

    for(SQInteger ip = 0; ip < count; ++ip) {
        const auto &i = ops[ip];
        const auto &f = a.facts[ip];
        // All initial appends execute once, in order. The foreach has one
        // entrance and one backedge, and its body can be copied verbatim.
        if(f.target >= 0 && (ip <= last_append || f.target <= last_append ||
           (f.target >= each && f.target <= back && ip != back))) return false;
        if(ip <= last_append && !f.fallthrough) return false;
        if(ip == make || ip == array || ip == each || ip == each+1) continue;
        if(f.writes.test(factory) || f.writes.test(list)) return false;
        if(ip > each+1 && ip < back) {
            if(f.target >= 0 || !f.fallthrough || f.reads.test(iter) || f.writes.test(iter) ||
               f.writes.test(value) || (f.reads.test(value) && i.op != _OP_CALL)) return false;
        }
        if(i.op == _OP_CALL) {
            if(!i._arg3) return false;
            for(SQInteger r = i._arg2; r < i._arg2+i._arg3; ++r)
                if(r == factory || r == list || (ip > each && ip < back && r == value)) return false;
            if(ip > each+1 && ip < back) {
                if(i._arg1 != value) return false;
                continue;
            }
            if(ip <= array || ip+1 >= count || i._arg1 != factory || i._arg3 != fp->_nparameters ||
               i._arg0 == 255 || a.live_in[ip+2].test(i._arg0) || a.leaders[ip+1]) return false;
            const auto &store = ops[ip+1];
            if(store.op == _OP_APPENDARRAY) {
                if(store._arg0 != list || store._arg2 != AAT_STACK || store._arg1 != i._arg0) return false;
            } else if(store.op == _OP_SET) {
                if(ip <= last_append || store._arg1 != list || store._arg0 != 255 ||
                   store._arg3 != i._arg0 || store._arg2 == i._arg0 ||
                   store._arg2 == factory || store._arg2 == list) return false;
            } else return false;
            // The factory ignores this. Erase only a private preparation
            // whose receiver slot has no other use.
            SQInteger prep = ip-1;
            while(prep >= 0 && !a.facts[prep].writes.test(i._arg2)) {
                if(a.leaders[prep+1] || a.facts[prep].reads.test(i._arg2)) return false;
                --prep;
            }
            if(prep < 0 || a.leaders[prep+1] || ops[prep].op != _OP_MOVE ||
               ops[prep]._arg0 != i._arg2 || ops[prep]._arg1 != 0 ||
               (i._arg2 != i._arg0 && a.live_in[ip+1].test(i._arg2))) return false;
            body[prep] = SQInstruction(_OP_LINE);
            ++ip;
        } else if(f.reads.test(factory) || f.reads.test(list) || i.op == _OP_SET ||
                  i.op == _OP_APPENDARRAY || i.op == _OP_POSTFOREACH || i.op == _OP_TAILCALL)
            return false;
    }

    const SQInteger cells = slots, base = cells + length*cp->_noutervalues;
    slots = base + fp->_stacksize;
    if(slots > SQJitLeafPlan::MAX_SCALAR_SLOTS) return false;
    std::vector<SQInteger> lm(fp->_nliterals);
    for(SQInteger n = 0; n < fp->_nliterals; ++n) lm[n] = add_lit(fp->_literals[n]);
    std::vector<SQInteger> offsets(count);
    SQInteger appended = 0;
    for(SQInteger ip = 0; ip < count; ++ip) {
        offsets[ip] = code.size();
        const auto &i = body[ip];
        if(ip == make || ip == array || ip == each-1) continue;
        if(ip == each) {
            for(SQInteger n = 0; n < length; ++n) {
                code.emplace_back(_OP_LOADINT, key, n);
                LocalClosureDesc d;
                d.proto = cp;
                d.tag_ip = code.size();
                for(SQInteger k = 0; k < cp->_noutervalues; ++k) d.capture_slots.push_back(cells+k*length+n);
                descs.push_back(std::move(d));
                code.emplace_back(_OP_LOADINT, value, 10000+n);
                code.insert(code.end(), body.begin()+each+2, body.begin()+back);
            }
            ip = back;
        } else if(i.op == _OP_CALL) {
            for(SQInteger n = 1; n < i._arg3; ++n) code.emplace_back(_OP_MOVE, base+n, i._arg2+n);
            for(SQInteger n = 0; n < create; ++n) {
                const auto &op = fp->_instructions[n];
                if(op.op == _OP_DLOAD && lm[op._arg3] > 255) return false;
                code.push_back(remap(op, base, lm, nullptr));
            }
            const auto &store = body[++ip];
            for(SQInteger k = 0; k < cp->_noutervalues; ++k) {
                const auto first = cells+k*length, src = base+captures[k];
                if(store.op == _OP_APPENDARRAY) code.emplace_back(_OP_MOVE, first+appended, src);
                else code.emplace_back(SQJIT_OP_CELL_SET, src, store._arg2, first, length);
            }
            if(store.op == _OP_APPENDARRAY) ++appended;
        } else code.push_back(i);
        if(code.size() > 1024) return false;
    }
    for(SQInteger ip = 0; ip < count; ++ip) {
        auto target = a.facts[ip].target;
        if(target >= 0 && (ip < each || ip > back)) code[offsets[ip]]._arg1 = offsets[target]-offsets[ip]-1;
    }
    return appended == length;
}
}
