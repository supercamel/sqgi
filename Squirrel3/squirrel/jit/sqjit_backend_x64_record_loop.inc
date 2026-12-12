// Counted loops over persistent records. Inline a bounded tree of ordinary
// calls, keeping all field effects in program order. Every check runs before
// the first store. In particular, two array elements may be the same object.
namespace {
struct RecordLoop {
    enum { MaxFrames = 16, MaxSlots = 768, MaxOps = 768, MaxElements = 4096 };
    enum Op { Input, Constant, Read, Write, Index, Add, Sub, Mul, Bits, Remainder, DecimalLength };
    struct Node {
        Op op;
        int a, b;
        SQInteger arg;
    };
    struct Val {
        enum Kind { Unknown, Integer, Instance, Table, Array, Callback, Key, Borrowed, Empty, False,
                    String, Map, Length, True, Decimal, TextLength };
        Kind kind;
        int id, source;
        SQObject sample;
        int stringField = -1;
        Val(Kind k = Unknown, int n = -1, int src = -1, SQObject obj = SQObjectPtr())
            : kind(k), id(n), source(src), sample(obj) {}
        bool scalarOrPointer() const {
            return kind == Integer || kind == Instance || kind == Table || kind == String;
        }
        bool text() const { return kind == Key || kind == String || kind == TextLength; }
    };
    struct Column {
        SQObjectPtr key;
        int id, mapSlot, mapField, keyField;
        std::vector<SQInteger *> addresses;
        SQTable *map;
    };
    struct Field {
        int index, input;
    };
    struct Source {
        // A root names a stack slot. A field names an earlier instance
        // source, so two different paths may reach the same object.
        int owner, field, id;
        SQClass *cls;
        std::vector<Field> fields;
        std::vector<void *> elements;
        SQFunctionProto *callback;
        std::vector<Column> columns;
        int required, modulus, length;
        bool strings;
        std::vector<int> stringFields;
    };
    struct Stride {
        int index, bias, modulus, step;
        SQInteger multiplier;
    };
    struct Capture {
        int source, index, id;
        std::vector<SQInteger *> addresses;
    };
    struct Method {
        SQClass *cls;
        int index;
        SQClosure *fn;
    };
    struct Cache {
        SQMemberCache *site;
        SQClass *cls;
        int kind, index;
    };
    struct Output {
        int slot;
        Val v;
    };

    SQFunctionProto *root;
    int header, exit, extent, ops = 0, calls = 0;
    int counter = -1, bound = -1;
    std::vector<Node> nodes;
    std::vector<Source> sources;
    std::vector<Cache> caches;
    std::vector<Capture> captures;
    std::vector<Method> methods;
    std::vector<SQObjectPtr> witnesses;
    std::vector<Output> outputs;
    std::vector<Val> slots, initial;
    std::vector<SQInteger> cells;
    std::vector<std::pair<int, int>> carried;
    std::vector<std::pair<int, SQInteger>> cycles;
    std::vector<Stride> strides;
    std::vector<SQMemberCache *> tableSites;
    bool linked = false, tableAccess = false, stringLength = false, integerString = false;
    int previousTemp = -1;
    Val temp;
    bool touched = false, writes = false, nonnegative = false;
    SQJitCode body;
    int callbackSlot = -1;
    bool reportedCallback = false;
    RecordLoop(SQFunctionProto *p, int h, int e)
        : root(p), header(h), exit(e), extent(p->_stacksize), slots(MaxSlots) {}
    SQClosure *callbackTarget() const {
        return callbackSlot >= 0 ? _closure(initial[callbackSlot].sample) : nullptr;
    }
    std::vector<int> callbackSlots() const {
        std::vector<int> out;
        for(int i = 0; i < (int)initial.size(); ++i)
            if(initial[i].kind == Val::Callback) out.push_back(i);
        return out;
    }

    SQInteger &cell(int id) { return cells[cells.size() - 1 - id]; }
    int add(Op op, int a = -1, int b = -1, SQInteger arg = 0) {
        nodes.push_back({op, a, b, arg});
        return (int)nodes.size() - 1;
    }
    Val number(SQInteger x) { return Val(Val::Integer, add(Constant, -1, -1, x)); }
    void witness(SQRefCounted *x, SQObjectType kind) {
        sqjit_keep_weak_reference(witnesses, x->GetWeakRef(kind));
    }
    Val input(int owner, int field, const SQObject &obj) {
        if(sq_type(obj) == OT_INTEGER) return Val(Val::Integer, add(Input));
        if(sq_type(obj) == OT_TABLE && field < 0) return Val(Val::Map, -1, owner);
        if(sq_type(obj) == OT_CLOSURE) {
            witness(_closure(obj), OT_CLOSURE);
            return Val(Val::Callback, -1, -1, obj);
        }
        if(sq_type(obj) != OT_INSTANCE && sq_type(obj) != OT_ARRAY)
            return Val(Val::Borrowed, -1, owner);
        auto *cls = sq_type(obj) == OT_INSTANCE ? _instance(obj)->_class : nullptr;
        if(cls) witness(cls, OT_CLASS);
        for(size_t k = 0; k < sources.size(); ++k) {
            auto &old = sources[k];
            if(old.owner == owner && old.field == field)
                return Val(cls ? Val::Instance : Val::Array, old.id, (int)k, obj);
        }
        int id = add(Input);
        sources.push_back({owner, field, id, cls, {}, {}, nullptr, {}, 0, -1, 0, false, {}});
        return Val(cls ? Val::Instance : Val::Array, id, (int)sources.size() - 1, obj);
    }
    Val binary(Op op, Val lhs, Val rhs, int mode = 0) {
        if(lhs.kind != Val::Integer || rhs.kind != Val::Integer) return {};
        return Val(Val::Integer, add(op, lhs.id, rhs.id, mode));
    }
    // A temporary text value carries only its length and the number of
    // pieces. Any use requiring its bytes or identity rejects this plan.
    Val lengthOf(Val v) {
        if(v.kind == Val::TextLength) return Val(Val::Integer, v.id);
        if(v.kind == Val::Integer) return Val(Val::Integer, add(DecimalLength, v.id));
        if(v.kind == Val::Key && _string(v.sample)->_len <= (1 << 20))
            return number(_string(v.sample)->_len);
        if(v.kind != Val::String) return {};
        auto *str = _string(v.sample);
        auto offset = (const char *)&str->_len - (const char *)str;
        return Val(Val::Integer, add(Read, v.id, -1, offset));
    }
    Val concatenate(Val lhs, Val rhs) {
        int pieces = (lhs.kind == Val::TextLength ? lhs.source : 1) +
                     (rhs.kind == Val::TextLength ? rhs.source : 1);
        if(pieces > 32) return {};
        auto a = lengthOf(lhs), b = lengthOf(rhs);
        auto length = binary(Add, a, b);
        return length.kind == Val::Integer ? Val(Val::TextLength, length.id, pieces) : Val();
    }
    // Recognize (i * constant + bias) % width with loop-invariant bias
    // and width. Verify invariance after discovering backedge assignments.
    bool stride(int index) {
        for(auto &s : strides) if(s.index == index) return true;
        int lhs = nodes[index].a, width = nodes[index].b, bias = -1;
        if(nodes[width].op != Input && nodes[width].op != Constant) return false;
        if(nodes[lhs].op == Add) {
            bias = nodes[lhs].b;
            if(nodes[bias].op != Input && nodes[bias].op != Constant) return false;
            lhs = nodes[lhs].a;
        }
        SQInteger factor = 1;
        if(nodes[lhs].op == Mul) {
            auto &k = nodes[nodes[lhs].b];
            if(k.op != Constant || k.arg <= 0) return false;
            factor = k.arg;
            lhs = nodes[lhs].a;
        }
        if(lhs != initial[root->_instructions[header]._arg2].id) return false;
        strides.push_back({index, bias, width, add(Input), factor});
        return true;
    }
    // Only proven index ranges may access these views.
    // The entry guard checks every reachable element, including unobserved
    // indices. Rebinding a field or resizing between calls is allowed.
    Val element(Val array, Val index) {
        if(index.kind != Val::Integer) return {};
        auto n = nodes[index.id];
        SQInteger limit = -1;
        if(n.op == Constant) limit = n.arg;
        if(n.op == Bits && n.arg == BW_AND && nodes[n.b].op == Constant) limit = nodes[n.b].arg;
        // The counter advances by one only while strictly below an int64
        // bound. Require a nonnegative starting point for signed remainder.
        auto &src = sources[array.source];
        if(n.op == Remainder) {
            if((n.a != initial[root->_instructions[header]._arg2].id || nodes[n.b].op != Constant) &&
               !stride(index.id)) return {};
            nonnegative = true;
            if(nodes[n.b].op == Constant) limit = nodes[n.b].arg - 1;
            else {
                if(src.modulus >= 0 && src.modulus != n.b) return {};
                src.modulus = n.b;
                limit = 0;
            }
        }
        auto *a = _array(array.sample);
        if(limit < 0 || limit >= MaxElements || limit >= a->Size()) return {};
        src.required = std::max(src.required, (int)limit + 1);
        src.elements.resize(src.modulus < 0 ? src.required : MaxElements);
        if(sq_type(a->_values[0]) == OT_STRING) {
            src.strings = true;
            return Val(Val::String, add(Index, array.id, index.id), array.source, a->_values[0]);
        }
        if(sq_type(a->_values[0]) == OT_TABLE)
            return Val(Val::Table, add(Index, array.id, index.id), array.source, a->_values[0]);
        if(sq_type(a->_values[0]) == OT_CLOSURE) {
            src.callback = _closure(a->_values[0])->_function;
            if(!src.callback) return {};
            witness(src.callback, OT_FUNCPROTO);
            return Val(Val::Callback, index.id, array.source, a->_values[0]);
        }
        if(sq_type(a->_values[0]) != OT_INSTANCE) return {};
        src.cls = _instance(a->_values[0])->_class;
        witness(src.cls, OT_CLASS);
        return Val(Val::Instance, add(Index, array.id, index.id), array.source, a->_values[0]);
    }
    Val member(Val self, Val key, SQMemberCache *site, int store = -1) {
        if(self.kind == Val::Array && store < 0) return element(self, key);
        if(self.text() && key.kind == Val::Key && store < 0 &&
           _string(key.sample) == _string(root->_sharedstate->_array_len_key)) {
            if(site) tableSites.push_back(site);
            stringLength = true;
            return Val(Val::Length);
        }
        if(self.kind == Val::Integer && key.kind == Val::Key && store < 0 &&
           _string(key.sample)->_len == 8 && !memcmp(_stringval(key.sample), _SC("tostring"), sq_rsl(8))) {
            if(site) tableSites.push_back(site);
            integerString = true;
            return Val(Val::Decimal);
        }
        bool dynamicKey = self.kind == Val::Map && key.kind == Val::String;
        if(dynamicKey || (self.kind == Val::Table && key.kind == Val::Key)) {
            // Table slots are not uniform offsets. Resolve a column of
            // borrowed addresses for rows with one literal key or for
            // keys from one array indexing a single table.
            const auto &element = dynamicKey ? key : self;
            auto &src = sources[element.source];
            if(src.elements.empty()) return {};
            int mapSlot = dynamicKey ? self.source : -1;
            int mapField = dynamicKey ? self.id : -1;
            int id = -1;
            for(auto &col : src.columns)
                if(col.mapSlot == mapSlot && col.mapField == mapField && col.keyField == key.stringField &&
                   (dynamicKey || _string(col.key) == _string(key.sample)))
                    id = col.id;
            if(id < 0) {
                if(src.columns.size() >= 32) return {};
                id = add(Input);
                src.columns.push_back({dynamicKey ? SQObjectPtr() : SQObjectPtr(key.sample),
                                       id, mapSlot, mapField, key.stringField, {}, nullptr});
            }
            tableAccess = true;
            if(site) tableSites.push_back(site);
            int receiver = key.stringField < 0 ? element.id : nodes[element.id].a;
            if(nodes[receiver].op != Index) return {};
            int selector = nodes[receiver].b;
            for(int k = id + 1; k < (int)nodes.size(); ++k)
                if(nodes[k].op == Index && nodes[k].a == id && nodes[k].b == selector)
                    return access(k, 0, store);
            return access(add(Index, id, selector), 0, store);
        }
        if(self.kind != Val::Instance || key.kind != Val::Key) return {};
        auto &src = sources[self.source];
        auto *cls = src.cls;
        if(!cls || !cls->_locked) return {};
        const auto *m = cls->_members->GetRawSlot(key.sample);
        if(!m || sq_type(*m) != OT_INTEGER) return {};
        const int index = (int)_member_idx(*m);
        if(site) {
            // Recursive calls may visit different classes at the same
            // bytecode site. Every path is guarded, but only the last
            // binding remains in the interpreter's cache after a trip.
            Cache binding{site, cls, _ismethod(*m) ? SQ_MEMBER_CACHE_INSTANCE_METHOD :
                          SQ_MEMBER_CACHE_INSTANCE_FIELD, index};
            auto it = std::find_if(caches.begin(), caches.end(), [site](const Cache &c) { return c.site == site; });
            if(it == caches.end()) caches.push_back(binding);
            else *it = binding;
        }
        if(_ismethod(*m)) {
            if(store >= 0 || index >= (int)cls->_methods.size()) return {};
            auto &fn = cls->_methods[index].val;
            if(sq_type(fn) != OT_CLOSURE) return {};
            witness(_closure(fn), OT_CLOSURE);
            methods.push_back({cls,index,_closure(fn)});
            return Val(Val::Callback, -1, -1, fn);
        }
        if(!_isfield(*m) || index >= (int)cls->_defaultvalues.size()) return {};
        const auto &x = _instance(self.sample)->_values[index];
        if(store < 0 && src.elements.empty() && (sq_type(x) == OT_INSTANCE || sq_type(x) == OT_ARRAY)) {
            if(sq_type(x) == OT_INSTANCE) linked = true;
            return input(self.source, index, x);
        }
        if(store < 0 && sq_type(x) == OT_TABLE && src.field < 0 && src.elements.empty())
            return Val(Val::Map, index, src.owner);
        const auto offset = (const char *)&x._unVal - (const char *)_instance(self.sample);
        if(store < 0 && sq_type(x) == OT_STRING) {
            if(std::find(src.stringFields.begin(), src.stringFields.end(), index) == src.stringFields.end())
                src.stringFields.push_back(index);
            Val text(Val::String, add(Read, self.id, -1, offset), self.source, x);
            text.stringField = index;
            return text;
        }
        if(sq_type(x) != OT_INTEGER) return {};
        auto value = access(self.id,offset,store);
        if(std::none_of(src.fields.begin(), src.fields.end(), [index](const Field &f) { return f.index == index; }))
            src.fields.push_back({index, value.id});
        return value;
    }
    Val access(int receiver, SQInteger offset, int store) {
        if(store < 0) {
            // Receiver equality is SSA identity. Any other receiver might
            // alias this one, so stop at its first write to this offset.
            for(int n = (int)nodes.size()-1; n >= 0; --n) {
                const auto &old = nodes[n];
                if(old.arg != offset) continue;
                if(old.op == Read && old.a == receiver) return Val(Val::Integer,n);
                if(old.op == Write) {
                    if(old.a == receiver) return Val(Val::Integer,old.b);
                    break;
                }
            }
            return Val(Val::Integer, add(Read, receiver, -1, offset));
        }
        writes = true;
        add(Write, receiver, store, offset);
        return Val(Val::Integer, store);
    }

    // Functions created at one lexical site can close over different cells,
    // or share one. Borrow the actual closed cells and keep writes ordered.
    Val outer(Val fn, int index, int store) {
        if(fn.kind != Val::Callback || fn.source < 0) return {};
        auto *p = sources[fn.source].callback;
        if(!p || index < 0 || index >= p->_noutervalues) return {};
        int id = -1;
        for(auto &x : captures)
            if(x.source == fn.source && x.index == index) id = x.id;
        if(id < 0) {
            id = add(Input);
            captures.push_back({fn.source,index,id,{}});
        }
        int receiver = -1;
        for(int k = id+1; k < (int)nodes.size(); ++k)
            if(nodes[k].op == Index && nodes[k].a == id && nodes[k].b == fn.id) receiver = k;
        if(receiver < 0) receiver = add(Index,id,fn.id);
        return access(receiver,0,store);
    }

    bool evaluate(SQFunctionProto *p, int base, int first, int last, int parent,
                  int inherited, int depth, Val &result, Val callee = {}) {
        if(depth > MaxFrames || base + p->_stacksize >= MaxSlots ||
           p->_sharedstate != root->_sharedstate || p->_bgenerator || p->_varparams ||
           p->_stacksize < p->_nparameters || p->_stacksize > MAX_FUNC_STACKSIZE ||
           first < 0 || last > p->_ninstructions || last - first > MaxOps) return false;
        if(depth) {
            SQBytecodeAnalysis analysis;
            if(!analysis.Build(p->_instructions, p->_ninstructions, p->_stacksize)) return false;
        }
        int top = std::max(inherited, base + (int)p->_stacksize);
        extent = std::max(extent, top);
        Val *s = slots.data() + base;
        auto literal = [&](int k) -> Val {
            if(k < 0 || k >= p->_nliterals) return {};
            auto &x = p->_literals[k];
            if(sq_type(x) == OT_INTEGER) return number(_integer(x));
            if(sq_type(x) == OT_STRING) return Val(Val::Key, -1, -1, x);
            return {};
        };
        for(int pc = first; pc < last; ++pc) {
            if(++ops > MaxOps) return false;
            auto i = p->_instructions[pc];
            int op = i.op, d = i._arg0, a = i._arg1, b = i._arg2, c = i._arg3;
            switch(op) {
            case _OP_LINE: break;
            case _OP_LOADINT: s[d] = number(a); break;
            case _OP_LOAD: case _OP_DLOAD:
                s[d] = literal(a);
                if(s[d].kind == Val::Unknown) return false;
                if(op == _OP_DLOAD) {
                    s[b] = literal(c);
                    if(s[b].kind == Val::Unknown) return false;
                }
                break;
            case _OP_MOVE: case _OP_DMOVE:
                if(s[a].kind == Val::Unknown) return false;
                s[d] = s[a];
                if(op == _OP_DMOVE) {
                    if(s[c].kind == Val::Unknown) return false;
                    s[b] = s[c];
                }
                break;
            case _OP_GET: case _OP_GETK: case _OP_PREPCALLK: case _OP_PREPCALL: {
                bool prep = op == _OP_PREPCALLK || op == _OP_PREPCALL;
                bool cached = op == _OP_GETK || op == _OP_PREPCALLK;
                auto self = s[op == _OP_GET ? a : b];
                auto key = cached ? literal(a) : s[op == _OP_GET ? b : a];
                auto r = member(self, key, cached ? p->MemberCacheAt(pc) : nullptr);
                if(r.kind == Val::Unknown) return false;
                if(prep) s[c] = self;
                temp = s[d];
                previousTemp = temp.kind == Val::Unknown && !depth ? d : -1;
                touched = true;
                s[d] = r;
                break;
            }
            case _OP_EXISTS:
                // Enter only when every key has a raw slot. Missing keys
                // take the normal insertion/delegation path in the VM.
                if(s[a].kind != Val::Map || s[b].kind != Val::String) return false;
                temp = member(s[a],s[b],nullptr);
                if(temp.kind != Val::Integer) return false;
                previousTemp = -1;
                touched = true;
                s[d] = Val(Val::True);
                break;
            case _OP_JZ:
                if(s[d].kind != Val::True) return false;
                break;
            case _OP_JMP:
                if(a < 0 || a > last - pc - 1) return false;
                pc += a;
                break;
            case _OP_SET: {
                if(s[c].kind != Val::Integer || member(s[a], s[b], nullptr, s[c].id).kind == Val::Unknown)
                    return false;
                if(d != 255) s[d] = s[c];
                break;
            }
            case _OP_COMPARITH: case _OP_INC: case _OP_PINC: {
                bool compound = op == _OP_COMPARITH;
                auto self = s[compound ? (unsigned)a >> 16 : a];
                auto left = member(self, s[b], nullptr);
                auto right = compound ? s[a & 65535] : number((int8_t)c);
                int token = compound ? c : '+';
                if(token != '+' && token != '-' && token != '*') return false;
                auto v = binary(token == '+' ? Add : token == '-' ? Sub : Mul, left, right);
                if(v.kind != Val::Integer || member(self, s[b], nullptr, v.id).kind == Val::Unknown)
                    return false;
                if(d != 255) s[d] = op == _OP_PINC ? left : v;
                break;
            }
            case _OP_MOD:
                if(s[a].kind != Val::Integer) return false;
                if(nodes[s[a].id].op == Constant && nodes[s[a].id].arg <= 0) return false;
                s[d] = binary(Remainder,s[b],s[a]);
                if(s[d].kind != Val::Integer) return false;
                break;
            case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_BITW:
                if(op == _OP_ADD && (s[b].text() || s[a].text())) {
                    s[d] = concatenate(s[b],s[a]);
                    if(s[d].kind == Val::Unknown) return false;
                    break;
                }
                s[d] = binary(op == _OP_ADD ? Add : op == _OP_SUB ? Sub : op == _OP_MUL ? Mul : Bits,
                              s[b], s[a], c);
                if(s[d].kind != Val::Integer) return false;
                break;
            case _OP_INCL: case _OP_PINCL: {
                auto old = s[a];
                s[a] = binary(Add, old, number((int8_t)c));
                if(s[a].kind != Val::Integer) return false;
                if(op == _OP_PINCL) {
                    if(d == a || d >= p->_stacksize) return false;
                    s[d] = old;
                }
                break;
            }
            case _OP_GETOUTER:
                s[d] = outer(callee,a,-1);
                if(s[d].kind != Val::Integer) return false;
                break;
            case _OP_SETOUTER:
                if(s[b].kind != Val::Integer || outer(callee,a,s[b].id).kind != Val::Integer) return false;
                if(d != 255) s[d] = s[b];
                break;
            case _OP_CALL: case _OP_TAILCALL: {
                if(s[a].kind == Val::Length && op == _OP_CALL && c == 1 && s[b].text()) {
                    auto length = lengthOf(s[b]);
                    if(length.kind != Val::Integer) return false;
                    if(d != 255) s[d] = length;
                    ++calls;
                    break;
                }
                if(s[a].kind == Val::Decimal && op == _OP_CALL && c == 1 && s[b].kind == Val::Integer) {
                    if(d != 255) s[d] = Val(Val::TextLength, add(DecimalLength,s[b].id), 1);
                    ++calls;
                    break;
                }
                if(s[a].kind != Val::Callback || !c || b + c > p->_stacksize) return false;
                Val fn = s[a];
                if(!depth && a > 0 && a < root->_nparameters && initial[a].kind == Val::Callback &&
                   _closure(initial[a].sample) == _closure(fn.sample)) callbackSlot = a;
                auto *cl = _closure(fn.sample);
                auto *child = cl->_function;
                if(!child || cl->_env || child->_nparameters != c || child->_ninstructions <= 0 ||
                   child->_ninstructions > MaxOps) return false;
                ++calls;
                if(op == _OP_TAILCALL) {
                    if(!depth) return false;
                    for(int k = 0; k < c; ++k) s[k] = s[b+k];
                    return evaluate(child, base, 0, child->_ninstructions, parent, top, depth+1, result, fn);
                }
                Val r;
                if(!evaluate(child, base+b, 0, child->_ninstructions, top, 0, depth+1, r, fn)) return false;
                if(d != 255) s[d] = r;
                break;
            }
            case _OP_RETURN:
                if(!depth) return false;
                result = d == 255 ? Val(Val::Empty) : s[a];
                if(result.kind == Val::Unknown) return false;
                for(int k = top; k >= parent; --k) slots[k] = Val(Val::Empty);
                return true;
            default: return false;
            }
        }
        return !depth;
    }

    static bool decimalLength(SQJitNativeCodeBuffer *b) {
        // For each bit width 1..64, floor(width * 1233 / 4096)
        // gives the only possible power-of-ten boundary for that width.
        // Zero has one digit. Keep the magnitude unsigned for INT64_MIN.
        static const uint64_t powers[] = {
            0, 10, 100, 1000, 10000, 100000, 1000000, 10000000, 100000000, 1000000000,
            10000000000ULL, 100000000000ULL, 1000000000000ULL, 10000000000000ULL,
            100000000000000ULL, 1000000000000000ULL, 10000000000000000ULL,
            100000000000000000ULL, 1000000000000000000ULL, 10000000000000000000ULL
        };
        static const unsigned char code[] = {
            0x48,0x99, 0x48,0x31,0xd0, 0x48,0x29,0xd0, // cqo, xor rax,rdx, sub rax,rdx
            0x48,0x89,0xc1, 0x48,0x83,0xc9,0x01,       // rcx = magnitude | 1
            0x48,0x0f,0xbd,0xc9, 0xff,0xc1,            // bsr rcx,rcx, inc ecx
            0x69,0xc9,0xd1,0x04,0,0, 0xc1,0xe9,0x0c,  // ecx = width * 1233 >> 12
            0x49,0x3b,0x04,0xc8, 0x48,0x83,0xd9,0xff, // add one if magnitude >= powers[rcx]
            0x48,0x29,0xd1, 0x48,0x89,0xc8             // add sign length, return in rax
        };
        if(!sqjit_native_emit_mov_r8_i64(b,(SQInteger)(intptr_t)powers)) return false;
        for(auto byte : code) if(!sqjit_native_emit_u8(b,byte)) return false;
        return true;
    }

    // The shared scalar emitter addresses cells downwards from RBP. This
    // leaf makes no calls, so every register except RAX/RCX and the frame
    // pointers can hold a value. Keep entry bindings live over the backedge.
    bool lower() {
        SQJitNativeCodeBuffer buf;
        auto *b = &buf;
        int count = (int)nodes.size();
        for(const auto &s : strides) {
            for(const auto &pair : carried)
                if(pair.first == s.bias || pair.first == s.modulus) return false;
            nodes[s.index] = {Input,-1,-1,0};
        }
        // A unit-stride nonnegative counter gives a cyclic index. Initialize
        // from the current OSR iteration and advance on taken edges only.
        bool clobbersRdxR8 = false;
        for(int id = 0; id < count; ++id) {
            auto &n = nodes[id];
            if(n.op == DecimalLength) clobbersRdxR8 = true;
            if(n.op != Remainder) continue;
            if(nodes[n.b].op != Constant) return false;
            auto divisor = nodes[n.b].arg;
            if(nonnegative && n.a == nodes[counter].a && sqjit_native_is_int32(divisor)) {
                cycles.push_back({id,divisor});
                n = {Input,-1,-1,0};
            } else clobbersRdxR8 = true;
        }
        std::vector<int> last(count, -1);
        auto use = [&](int id, int pc) { if(id >= 0) last[id] = pc; };
        for(auto &o : outputs) if(o.v.scalarOrPointer()) use(o.v.id, count);
        for(auto &pair : carried) use(pair.second, count);
        use(bound, count);
        for(auto &s : strides) {
            use(s.modulus, count);
            use(s.step, count);
        }
        // Strength reduction can leave a dead multiply/add chain. All
        // loads here are validated at entry and have no observable effects.
        for(int n = count-1; n >= 0; --n) {
            if(last[n] < 0 && nodes[n].op != Write) continue;
            for(int arg : {nodes[n].a, nodes[n].b})
                if(arg >= 0 && last[arg] < 0) use(arg, n);
        }
        buf.integer_registers.assign(count, -1);
        const int regs[] = {8, 9, 10, 11, 2, 6, 7, 3, 12, 13, 14, 15};
        int freeAt[16] = {};
        for(int pass = 0; pass < 2; ++pass) {
            for(int n = 0; n < count; ++n) {
                if((nodes[n].op == Input) != (pass == 0) || last[n] < 0 ||
                   nodes[n].op == Constant) continue;
                for(int reg : regs) {
                    if(freeAt[reg] > n || (clobbersRdxR8 && (reg == 2 || reg == 8))) continue;
                    buf.integer_registers[n] = (signed char)reg;
                    freeAt[reg] = pass ? last[n] : count+1;
                    break;
                }
            }
        }
        auto byte = [&](unsigned char x) { return sqjit_native_emit_u8(b, x); };
        if(!sqjit_native_emit_push_rbp(b) || !sqjit_native_emit_push_abi_preserved_arg_regs(b) ||
           !sqjit_native_emit_push_rbx(b) || !sqjit_native_emit_push_r12(b) || !sqjit_native_emit_push_r13(b) ||
           !sqjit_native_emit_push_r14(b) || !sqjit_native_emit_push_r15(b) ||
           !byte(0x48) || !byte(0x89) || !byte(SQJIT_ABI_WIN64 ? 0xcd : 0xfd)) return false;
        for(int n = 0; n < count; ++n)
            if(nodes[n].op == Input && !sqjit_native_sync_pinned_slot_from_local(b, n)) return false;
        SQInteger begin = buf.size;
        int inRax = -1;
        auto load = [&](int id) {
            if(inRax == id) return true;
            inRax = id;
            return nodes[id].op == Constant ? sqjit_native_emit_mov_rax_imm64(b, nodes[id].arg)
                                            : sqjit_native_emit_mov_rax_mem(b, id);
        };
        for(int k = 0; k < count; ++k) {
            auto n = nodes[k];
            if(n.op == Constant || n.op == Input || (last[k] < 0 && n.op != Write)) continue;
            if(!load(n.a)) return false;
            bool imm = n.b >= 0 && nodes[n.b].op == Constant;
            SQInteger value = imm ? nodes[n.b].arg : 0;
            bool small = imm && sqjit_native_is_int32(value);
            switch(n.op) {
            case Read: // mov rax,[rax + field]
                if(!byte(0x48) || !byte(0x8b) || !byte(0x80) || !sqjit_native_emit_i32(b, n.arg)) return false;
                break;
            case Write: // mov [rax + field],rcx
                if(!sqjit_native_emit_mov_rcx_mem(b,n.b) || !byte(0x48) || !byte(0x89) || !byte(0x88) ||
                   !sqjit_native_emit_i32(b,n.arg)) return false;
                continue;
            case Index: // mov rax,[rax + rcx*8]
                if(!sqjit_native_emit_mov_rcx_mem(b,n.b) || !byte(0x48) || !byte(0x8b) ||
                   !byte(0x04) || !byte(0xc8)) return false;
                break;
            case Add:
                if(!(small ? sqjit_native_emit_add_rax_i32(b,value) : sqjit_native_emit_add_rax_mem(b,n.b)))
                    return false;
                break;
            case Sub:
                if(!(small ? sqjit_native_emit_sub_rax_i32(b,value) : sqjit_native_emit_sub_rax_mem(b,n.b)))
                    return false;
                break;
            case Mul:
                if(!(small ? sqjit_native_emit_imul_rax_i32(b,value) : sqjit_native_emit_imul_rax_mem(b,n.b)))
                    return false;
                break;
            case Bits:
                if(!sqjit_native_emit_bitwise_rax(b, (unsigned char)n.arg, n.b, imm ? &value : nullptr))
                    return false;
                break;
            case Remainder:
                if(!sqjit_native_emit_divmod_constant(b,value,true)) return false;
                break;
            case DecimalLength:
                if(!decimalLength(b)) return false;
                break;
            default: return false;
            }
            if(!sqjit_native_emit_mov_mem_rax(b,k)) return false;
            inRax = k;
        }
        // Exit before replacing any old induction values. A postfix result
        // in a caller slot must see the penultimate counter on loop exit.
        SQInteger done, back;
        if(!load(counter) || !sqjit_native_emit_cmp_rax_mem(b,bound) ||
           !sqjit_native_emit_jcc_placeholder(b,SQ_JIT_JCC_GE,&done)) return false;
        for(auto &pair : carried)
            if(!load(pair.second) || !sqjit_native_emit_mov_mem_rax(b,pair.first)) return false;
        for(auto &cycle : cycles) {
            if(!load(cycle.first) || !byte(0x31) || !byte(0xc9) || // xor ecx,ecx
               !sqjit_native_emit_add_rax_i32(b,1) || !sqjit_native_emit_cmp_rax_i32(b,cycle.second) ||
               !byte(0x48) || !byte(0x0f) || !byte(0x44) || !byte(0xc1) || // cmove rax,rcx
               !sqjit_native_emit_mov_mem_rax(b,cycle.first)) return false;
            inRax = -1;
        }
        for(auto &s : strides) {
            // Both operands are below the guarded width. Subtract it
            // once and select the unreduced sum if there was a borrow.
            if(!load(s.index) || !sqjit_native_emit_add_rax_mem(b,s.step) ||
               !byte(0x48) || !byte(0x89) || !byte(0xc1) || // mov rcx,rax
               !sqjit_native_emit_sub_rax_mem(b,s.modulus) ||
               !byte(0x48) || !byte(0x0f) || !byte(0x42) || !byte(0xc1) || // cmovb rax,rcx
               !sqjit_native_emit_mov_mem_rax(b,s.index)) return false;
            inRax = -1;
        }
        if(!sqjit_native_emit_jmp_placeholder(b,&back) || !sqjit_native_patch_i32(b,back,begin-back-4) ||
           !sqjit_native_patch_i32(b,done,buf.size-done-4)) return false;
        inRax = counter; // The taken exit edge bypasses the backedge moves.
        for(auto &o : outputs) {
            if(!o.v.scalarOrPointer()) continue;
            int id = o.v.id;
            if(buf.integer_registers[id] >= 0 && (!load(id) || !sqjit_native_emit_mov_local_mem_rax(b,id)))
                return false;
        }
        if(!sqjit_native_emit_pop_r15(b) || !sqjit_native_emit_pop_r14(b) || !sqjit_native_emit_pop_r13(b) ||
           !sqjit_native_emit_pop_r12(b) || !sqjit_native_emit_pop_rbx(b) ||
           !sqjit_native_emit_pop_abi_preserved_arg_regs(b) || !sqjit_native_emit_pop_rbp(b) ||
           !sqjit_native_emit_ret(b)) return false;
        cells.resize(count);
        for(int n = 0; n < count; ++n) if(nodes[n].op == Constant) cell(n) = nodes[n].arg;
        return body.Install(buf.Bytes(), buf.size);
    }

    bool build(SQObjectPtr *stack, const SQBytecodeAnalysis &analysis) {
        auto &test = root->_instructions[header];
        if(test.op != _OP_JCMP || test._arg3 != CMP_L || test._arg2 == test._arg0 ||
           sq_type(stack[test._arg2]) != OT_INTEGER || sq_type(stack[test._arg0]) != OT_INTEGER)
            return false;
        const auto &live = analysis.live_in[header];
        for(int i = 0; i < root->_stacksize; ++i)
            if(live.test(i)) slots[i] = input(i, -1, stack[i]);
        initial.assign(slots.begin(), slots.begin()+root->_stacksize);
        Val r;
        if(!evaluate(root,0,header+1,exit-1,0,0,0,r) || (!writes && !linked) || (!calls && !tableAccess))
            return false;
        for(int i = 0; i < root->_stacksize; ++i) {
            Val old = initial[i], v = slots[i];
            if(v.kind == old.kind && v.id == old.id && v.source == old.source &&
               (v.kind != Val::Callback || _closure(v.sample) == _closure(old.sample))) continue;
            if(live.test(i)) {
                if(v.kind != Val::Integer || old.kind != Val::Integer || i == test._arg0) return false;
                carried.push_back({old.id, v.id});
            }
            // A discarded call can leave a method in a caller scratch
            // slot. Only exact, guarded closures have a stable identity.
            bool fixedClosure = v.kind == Val::Callback && v.source < 0;
            if(!v.scalarOrPointer() && !fixedClosure && v.kind != Val::Empty && v.kind != Val::True)
                return false;
            outputs.push_back({i,v});
        }
        // Backedge assignments use distinct SSA sources. Leave cyclic moves
        // and changing reference owners to the ordinary interpreter.
        for(auto &a : carried)
            for(auto &b : carried) if(a.first == b.second) return false;
        bound = initial[test._arg0].id;
        counter = slots[test._arg2].id;
        if(counter < 0 || bound < 0) return false;
        auto &step = nodes[counter];
        if(step.op != Add || step.a != initial[test._arg2].id ||
           nodes[step.b].op != Constant || nodes[step.b].arg != 1) return false;
        if(previousTemp >= 0) {
            // A GET can exchange a scratch slot before its first definition.
            // With at least two trips the previous iteration's constant is known.
            temp = slots[previousTemp];
            if(temp.kind != Val::Integer || nodes[temp.id].op != Constant) return false;
        }
        if(!touched || temp.kind == Val::Unknown || temp.kind == Val::Borrowed) return false;
        if(temp.kind == Val::Map) {
            // GET can replace its own receiver. Only a map that is
            // actually checked at entry is known to leave an owner here.
            bool guarded = false;
            for(const auto &src : sources)
                for(const auto &col : src.columns)
                    if(col.mapSlot == temp.source && col.mapField == temp.id) guarded = true;
            if(!guarded) return false;
        }
        // On the last failed integer JCMP an owning temp is replaced by false.
        if(temp.kind != Val::Integer && temp.kind != Val::Empty && temp.kind != Val::True)
            temp = Val(Val::False);
        outputs.push_back({-1,temp});
        size_t addresses = 0;
        for(auto &src : sources) {
            // Every field of a fixed receiver in a read-only loop is
            // invariant for this entry. A store through any other path
            // could alias the receiver, so keep all such loads in order.
            for(auto &field : src.fields) {
                if(writes || !src.elements.empty()) field.input = -1;
                else nodes[field.input] = {Input,-1,-1,0};
            }
            addresses += (1 + src.columns.size()) * src.elements.size();
            if(addresses > 32 * MaxElements) return false;
            for(auto &col : src.columns) col.addresses.resize(src.elements.size());
        }
        for(auto &x : captures) {
            addresses += sources[x.source].elements.size();
            if(addresses > 32 * MaxElements) return false;
            x.addresses.resize(sources[x.source].elements.size());
        }
        if(!lower()) return false;
        std::vector<Node>().swap(nodes);
        std::vector<Val>().swap(slots);
        std::vector<std::pair<int,int>>().swap(carried);
        return true;
    }

    bool prepare(SQVM *vm, SQObjectPtr *stack) {
        const auto &test = root->_instructions[header];
        if(vm->_stackbase + extent + MIN_STACK_OVERHEAD >= (SQInteger)vm->_stack.size()) return false;
        for(const auto &w : witnesses) {
            auto &v = _weakref(w)->_obj;
            if(sq_type(v) == OT_NULL || (sq_type(v) == OT_CLOSURE && _closure(v)->_env)) return false;
        }
        // Locked class fields keep their offsets. Methods can be replaced
        // independently, so verify the exact closure at each used slot.
        for(const auto &m : methods) {
            const auto &current = m.cls->_methods[m.index].val;
            if(sq_type(current) != OT_CLOSURE || _closure(current) != m.fn) return false;
        }
        for(int i = 0; i < root->_stacksize; ++i) {
            const auto &v = initial[i];
            if(v.kind == Val::Integer) {
                if(sq_type(stack[i]) != OT_INTEGER) return false;
                cell(v.id) = _integer(stack[i]);
            }
            if(v.kind == Val::Callback && (sq_type(stack[i]) != OT_CLOSURE ||
               _closure(stack[i]) != _closure(v.sample))) return false;
        }
        if(_integer(stack[test._arg2]) >= _integer(stack[test._arg0]) ||
           (nonnegative && _integer(stack[test._arg2]) < 0)) return false;
        if(previousTemp >= 0 && _integer(stack[test._arg2])+1 == _integer(stack[test._arg0])) return false;
        if(stringLength) {
            auto *ss = root->_sharedstate;
            const auto &delegate = ss->_string_default_delegate;
            if(sq_type(delegate) != OT_TABLE) return false;
            const auto *slot = _table(delegate)->GetRawSlot(ss->_array_len_key);
            if(!slot || sq_type(*slot) != OT_NATIVECLOSURE ||
               !sq_nativeclosure_is_default_len(_nativeclosure(*slot))) return false;
        }
        if(integerString) {
            auto &delegate = root->_sharedstate->_number_default_delegate;
            SQObjectPtr fn;
            if(sq_type(delegate) != OT_TABLE || !_table(delegate)->GetStr(_SC("tostring"),8,fn) ||
               sq_type(fn) != OT_NATIVECLOSURE || !sq_nativeclosure_is_default_tostring(_nativeclosure(fn)))
                return false;
        }
        for(auto &cycle : cycles) cell(cycle.first) = _integer(stack[test._arg2]) % cycle.second;
        for(auto &s : strides) {
            SQInteger width = cell(s.modulus), offset = s.bias < 0 ? 0 : cell(s.bias);
            if(width <= 0 || width > MaxElements || offset < 0) return false;
            // Signed overflow in the original multiply or add would change
            // the remainder and could turn an array index negative.
            auto maxIndex = (std::numeric_limits<SQInteger>::max() - offset) / s.multiplier;
            if(_integer(stack[test._arg0]) - 1 > maxIndex) return false;
            cell(s.index) = (_integer(stack[test._arg2]) * s.multiplier + offset) % width;
            cell(s.step) = s.multiplier % width;
        }
        // An old class owner may be the last reference. Leave eviction
        // to the VM. Table hints are key-checked on every interpreter hit.
        for(auto *site : tableSites) if(sq_type(site->_owner) != OT_NULL) return false;
        for(auto &src : sources) {
            const SQObject *v;
            if(src.field < 0) v = &stack[src.owner];
            else {
                // Only unindexed instances may own a field source. The
                // parent was checked and rebound on this same entry.
                auto *parent = (SQInstance *)(intptr_t)cell(sources[src.owner].id);
                v = &parent->_values[src.field];
            }
            auto valid = [&](const SQObject &obj) {
                if(sq_type(obj) != OT_INSTANCE || _instance(obj)->_class != src.cls) return false;
                for(auto &field : src.fields) {
                    auto &v = _instance(obj)->_values[field.index];
                    if(sq_type(v) != OT_INTEGER) return false;
                    if(field.input >= 0) cell(field.input) = _integer(v);
                }
                for(int index : src.stringFields) {
                    auto &x = _instance(obj)->_values[index];
                    if(sq_type(x) != OT_STRING || _string(x)->_len > (1 << 20)) return false;
                }
                return true;
            };
            if(src.elements.empty() && src.cls) {
                if(!valid(*v)) return false;
                cell(src.id) = (SQInteger)(intptr_t)_instance(*v);
            } else {
                src.length = src.required;
                if(src.modulus >= 0) src.length = std::max(src.length, (int)cell(src.modulus));
                if(sq_type(*v) != OT_ARRAY || _array(*v)->Size() < src.length) return false;
                for(auto &col : src.columns) {
                    if(col.mapSlot < 0) continue;
                    const SQObject *map = &stack[col.mapSlot];
                    if(col.mapField >= 0) {
                        const auto &owner = initial[col.mapSlot];
                        if(owner.kind != Val::Instance || sq_type(*map) != OT_INSTANCE ||
                           _instance(*map)->_class != sources[owner.source].cls) return false;
                        map = &_instance(*map)->_values[col.mapField];
                    }
                    if(sq_type(*map) != OT_TABLE || _table(*map)->_jit_epoch_guard) return false;
                    col.map = _table(*map);
                }
                for(int n = 0; n < src.length; ++n) {
                    auto &x = _array(*v)->_values[n];
                    if(src.strings) {
                        if(sq_type(x) != OT_STRING || _string(x)->_len > (1 << 20)) return false;
                        src.elements[n] = _string(x);
                        for(auto &col : src.columns) {
                            auto *slot = col.map->GetRawSlot(x);
                            if(!slot || sq_type(*slot) != OT_INTEGER) return false;
                            col.addresses[n] = &_integer(*slot);
                        }
                    } else if(!src.cls && !src.columns.empty()) {
                        if(sq_type(x) != OT_TABLE || _table(x)->_jit_epoch_guard) return false;
                        auto *row = _table(x);
                        src.elements[n] = row;
                        for(auto &col : src.columns) {
                            auto *slot = row->GetRawSlot(col.key);
                            if(!slot || sq_type(*slot) != OT_INTEGER) return false;
                            col.addresses[n] = &_integer(*slot);
                        }
                    } else if(src.callback) {
                        if(sq_type(x) != OT_CLOSURE || _closure(x)->_function != src.callback ||
                           _closure(x)->_env) return false;
                        src.elements[n] = _closure(x);
                    } else {
                        if(!valid(x)) return false;
                        src.elements[n] = _instance(x);
                        for(auto &col : src.columns) {
                            auto *slot = col.map->GetRawSlot(_instance(x)->_values[col.keyField]);
                            if(!slot || sq_type(*slot) != OT_INTEGER) return false;
                            col.addresses[n] = &_integer(*slot);
                        }
                    }
                }
                cell(src.id) = (SQInteger)(intptr_t)src.elements.data();
                for(auto &col : src.columns) cell(col.id) = (SQInteger)(intptr_t)col.addresses.data();
            }
        }
        for(auto &x : captures) {
            auto &functions = sources[x.source].elements;
            for(int k = 0; k < sources[x.source].length; ++k) {
                auto &v = static_cast<SQClosure *>(functions[k])->_outervalues[x.index];
                if(sq_type(v) != OT_OUTER) return false;
                auto *o = _outer(v);
                if(o->_valptr != &o->_value || sq_type(o->_value) != OT_INTEGER) return false;
                x.addresses[k] = &_integer(o->_value);
            }
            cell(x.id) = (SQInteger)(intptr_t)x.addresses.data();
        }
        for(auto &c : caches)
            if(sq_type(c.site->_owner) != OT_NULL &&
               (sq_type(c.site->_owner) != OT_CLASS || _class(c.site->_owner) != c.cls)) return false;
        // Do not suppress observable destruction while replacing the callee
        // window. All borrowed sources retain independent owners throughout.
        for(int i = root->_stacksize; i <= extent; ++i)
            if(sq_type(stack[i]) != OT_NULL) return false;
        auto old = [&](const Output &o) -> SQObjectPtr & { return o.slot < 0 ? vm->temp_reg : stack[o.slot]; };
        for(const auto &o : outputs) {
            const auto &v = old(o);
            if(!ISREFCOUNTED(sq_type(v))) continue;
            // The VM may leave the previous label in temp_reg. An unshared
            // temporary string has no release hook or intern-table entry.
            // Normal SQObjectPtr publication still releases that owner.
            if(sq_type(v) == OT_STRING && !_string(v)->_instringtable && !_string(v)->_weakref)
                continue;
            SQUnsignedInteger lost = 0;
            for(const auto &other : outputs)
                if(sq_type(old(other)) == sq_type(v) && _rawval(old(other)) == _rawval(v)) ++lost;
            if(_refcounted(v)->_uiRef <= lost) return false;
        }
        return true;
    }

    SQInteger execute(SQVM *vm, SQObjectPtr *stack, SQInteger *next, SQJitContext &ctx) {
        if(!prepare(vm,stack)) return SQ_JIT_NATIVE_GUARD_FAILED;
        for(auto &c : caches) {
            c.site->SetOwner(c.cls);
            c.site->_kind = c.kind;
            c.site->_index = c.index;
        }
        reinterpret_cast<void (*)(SQInteger *)>(body.Entry())(cells.data()+cells.size());
        for(auto &o : outputs) {
            auto &dest = o.slot < 0 ? vm->temp_reg : stack[o.slot];
            switch(o.v.kind) {
            case Val::Integer: dest = cell(o.v.id); break;
            case Val::Instance: dest = (SQInstance *)(intptr_t)cell(o.v.id); break;
            case Val::Table: dest = (SQTable *)(intptr_t)cell(o.v.id); break;
            case Val::String: dest = (SQString *)(intptr_t)cell(o.v.id); break;
            case Val::Callback: dest = _closure(o.v.sample); break;
            case Val::True: dest = true; break;
            case Val::Empty: dest.Null(); break;
            default: dest = false; break;
            }
        }
        *next = exit;
        if(ctx.trace && callbackSlot >= 0 && !reportedCallback) {
            reportedCallback = true;
            const auto &callback = initial[callbackSlot].sample;
            scprintf(_SC("[sqjit] executed record callback %s\n"),
                     sqjit_diag_proto_name(_closure(callback)->_function));
        }
        return SQ_JIT_NATIVE_RETURNED;
    }
};
} // namespace
