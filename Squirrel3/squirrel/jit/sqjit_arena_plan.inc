// Fixed-point analysis for both native arena emitters. Arguments can include
// read-only projections. Only scalar results cross the VM boundary.
// Each unit represents one root, constructor, method on a particular
// class, or statically bound function.
// Included in the backend anonymous namespace alongside sqjit_arena_runtime.inc.
struct SQJitArenaInput {
    enum { Limit = 32, MaxDepth = 3 };
    // Arguments, own properties of table arguments and closure captures
    // can share the same numeric slot. Resolve each at native entry.
    enum Source : uint8_t { Capture, Predicate, Member, CapturedMember, Factory, Argument, Rows };
    SQInteger parameter;
    SQObjectPtr key;
    SQObjectType type;
    uint8_t depth; // Array levels before a string leaf, zero for table rows.
    Source source;
    struct Column { SQObjectPtr name; SQObjectType type; };
    std::vector<Column> columns;

    int column(const SQObjectPtr &name) const {
        if(sq_type(name) != OT_STRING) return -1;
        for(size_t k = 0; k < columns.size(); ++k)
            if(_rawval(columns[k].name) == _rawval(name)) return (int)k;
        return -1;
    }

    // The byte map is valid only for a pure predicate with no mutable
    // lookup or length delegate. Resolve the current closure on every call.
    static const SQByteScan *predicate(SQClosure *fn) {
        if(!fn || fn->_env || fn->_function->_noutervalues) return nullptr;
        auto *scan = SQByteScan::Get(fn->_function);
        return scan && scan->outer < 0 && scan->length_key < 0 ? scan : nullptr;
    }

    static bool hasArrayArgument(const SQFunctionProto *p, const SQObjectPtr *stack) {
        if(!p || !stack || p->_nparameters > 8 || p->_nparameters > p->_stacksize) return false;
        for(SQInteger i = 1; i < p->_nparameters; ++i)
            if(sq_type(stack[i]) == OT_ARRAY) return true;
        return false;
    }

    // Filter direct uses before analyzing with the lexical root. The
    // dataflow pass must also prove that every copy is unobservable.
    static bool canSubstituteRoot(SQFunctionProto *p) {
        if(p->_nparameters < 1 || p->_nparameters > 8 || p->_nparameters > p->_stacksize ||
           p->_ninstructions > 512 || p->_stacksize > 128) return false;
        for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
            const auto &i = p->_instructions[ip];
            const auto f = sq_bytecode_facts(i, ip, p->_stacksize);
            if(!f.valid || f.writes.test(0) ||
               (f.reads.test(0) && i.op != _OP_MOVE && i.op != _OP_DMOVE)) return false;
        }
        return true;
    }

    // Sample one path to select a layout. Binding checks every sibling
    // before native code can see a view, including after a rebind.
    static uint8_t arrayDepth(const SQObjectPtr &value) {
        uint8_t depth = 0;
        auto *sample = &value;
        while(sq_type(*sample) == OT_ARRAY) {
            if(++depth > MaxDepth) return 0;
            const auto &items = _array(*sample)->_values;
            if(!items.size()) return depth;
            sample = &items[0];
        }
        return sq_type(*sample) == OT_STRING ? depth : 0;
    }
};

#include "sqjit_arena_records.inc"

template<class UnitCode>
struct SQJitArenaPlan {
    enum AKind : uint8_t {
        AK_UNSET = 0,
        AK_VOID,
        AK_NULL,
        AK_INT,
        AK_FLOAT,
        AK_BOOL,
        AK_OBJ,        // mask = bitmask of klass_ids
        AK_ARR,        // mask = bitmask of arr_site_ids
        AK_TBL,        // mask = bitmask of tbl_site_ids
        AK_ROOT,       // root table (stack[0])
        AK_STR_LIT,    // immutable literal, str_lit is null after merging distinct strings
        AK_VIEW,       // immutable bytes, not a canonical table key
        AK_PARTS,      // read-only array, mask = remaining array levels inside it
        AK_FUNC_REF,   // ref_id = free_func_id
        AK_PREP_CTOR,  // ref_id = klass_id
        AK_PREP_METHOD,// mask = recv klass_mask, str_lit = method name
        AK_PREP_ARR,   // ref_id: 0=append, 1=len, 2=sort, 3=pop, 4=clear
        AK_PREP_NUM,   // ref_id: 0=tofloat, 1=tointeger
        AK_PREP_FREE,  // ref_id = free_func_id
        AK_BASE,       // ref_id = unit containing the base lookup
        AK_PREP_BASE,  // ref_id = bound method, this remains the derived instance
        AK_PREP_MATH,  // ref_id = checked SQNativeMathKind
        AK_PREP_STRING_LEN,
        AK_PREP_TEXT,
        AK_PREP_TABLE_LEN,
        AK_PREP_LOOKUP,   // captured pure lookup, stored as its borrowed table
        AK_PREP_PREDICATE, // captured byte predicate with no upvalues
        AK_PREP_SCAN,     // a local byte predicate, stored as its captured array
        AK_PREP_ARRAY_CTOR,
        AK_ITER,       // private foreach cursor, only consumed by FOREACH
        AK_MIXED,      // private numeric payload with a separate null/int/float tag
        AK_INPUT,      // only literal reads of scalar fields on a table parameter
        AK_SET,        // borrowed table, membership tests only
        AK_ROWS,       // captured array of tables, ref_id identifies its layout
        AK_ROW,        // borrowed row, literal field reads only
        AK_FIXED,      // private literal array with constant-index accesses
        AK_CONFLICT
    };
    enum TextMethod { TEXT_FIND, TEXT_SLICE, TEXT_LOWER, TEXT_UPPER, TEXT_INTEGER,
                      TEXT_SPLIT, TEXT_JOIN, TEXT_ARRAY_JOIN, TEXT_STRING_SPLIT };
    static bool is_text(AKind k) { return k == AK_STR_LIT || k == AK_VIEW; }
    static bool view_null_test(AKind a, AKind b) {
        return (a == AK_NULL && (b == AK_VIEW || b == AK_PARTS)) ||
               (b == AK_NULL && (a == AK_VIEW || a == AK_PARTS));
    }

    struct AType {
        AKind kind = AK_UNSET;
        uint32_t mask = 0;
        int32_t ref_id = -1;
        SQString *str_lit = nullptr;
        bool nullable = false;

        bool operator==(const AType &o) const {
            return kind == o.kind && mask == o.mask && ref_id == o.ref_id &&
                   str_lit == o.str_lit && nullable == o.nullable;
        }
        bool operator!=(const AType &o) const { return !(*this == o); }
    };

    struct ClassInfo {
        SQClass *cls = nullptr;
        SQJitClassBinding binding;
        std::vector<AType> field_types;
        std::map<SQString *, SQInteger> field_map;
        std::map<SQString *, SQInteger> method_unit; // method name -> unit_id
        SQInteger ctor_unit = -1;
    };

    enum UnitKind { U_ROOT, U_CTOR, U_METHOD, U_FREE };
    struct ArenaUnit : UnitCode {
        UnitKind kind = U_ROOT;
        SQFunctionProto *proto = nullptr;
        SQClosure *closure = nullptr;
        SQInteger owner_klass = -1;
        SQString *method_name = nullptr;
        // Static types need a tag only on edges into a live mixed slot.
        std::map<SQInteger, std::vector<std::pair<SQInteger,AKind>>> promotions;
        std::vector<AType> param_types;
        AType ret_type;
        std::map<SQString *, SQInteger> base_methods;
        SQBytecodeAnalysis analysis;
        // Private arrays can omit their descriptor if their shape never
        // changes. Track up to eight scalar kinds, one nibble per element.
        // No register may be read before its defining literal instruction.
        std::map<int,int> offsets;
        int fixedIndex(int ip, const AType &type) const {
            int key = proto->_instructions[ip]._arg2;
            for(int n = ip - 1; n >= 0 && !analysis.leaders[n+1]; --n) {
                if(!analysis.facts[n].writes.test(key)) continue;
                const auto &load = proto->_instructions[n];
                if(load.op == _OP_LOADINT && load._arg0 == key &&
                   load._arg1 >= 0 && load._arg1 < type.ref_id) return load._arg1;
                break;
            }
            return -1;
        }
        AType fixedLiteral(int ip, bool copies) {
            const auto &init = proto->_instructions[ip];
            const int count = init._arg1;
            AType t;
            if(count < 1 || count > 8 || ip + count >= proto->_ninstructions) return t;
            bool text = false, number = false;
            int puts[8], at = ip;
            for(int k = 0; k < count; ++k) {
                do {
                    if(++at >= proto->_ninstructions || analysis.leaders[at]) return AType();
                    if(analysis.facts[at].writes.test(init._arg0)) return AType();
                } while(!analysis.facts[at].reads.test(init._arg0));
                const auto &put = proto->_instructions[at];
                if(put.op != _OP_APPENDARRAY || put._arg0 != init._arg0) return AType();
                AKind kind;
                if(put._arg2 == AAT_INT) kind = AK_INT;
                else if(put._arg2 == AAT_STACK && put._arg1 != init._arg0) {
                    // In a homogeneous clone graph the value can be
                    // computed between appends. Validate at the actual store.
                    if(copies) kind = AK_INT;
                    else if(at == ip+1+k && put._arg1 >= 0 && put._arg1 < init._arg0)
                        kind = state[ip][put._arg1].kind;
                    else return AType();
                } else return AType();
                if(kind == AK_STR_LIT) text = true;
                else if(kind == AK_INT) number = true;
                else return AType();
                puts[k] = at;
                t.mask |= (uint32_t)kind << (4*k);
            }
            if(!number || (!copies && !text)) return AType();
            t.kind = AK_FIXED;
            t.ref_id = count;
            for(int k = 0; k < count; ++k) offsets[puts[k]] = k;
            return t;
        }
        static int capture(SQFunctionProto *p, int child) {
            return (int)_integer(_funcproto(p->_functions[child])->_outervalues[0]._src);
        }
        bool analyzeCode() {
            // The general bytecode API treats every call in a capturing
            // function as a read of all locals. A private predicate captures
            // one stable array handle. All element mutations remain visible.
            std::vector<SQInstruction> lowered;
            for(int ip = 0; ip < proto->_ninstructions; ++ip) {
                const auto &i = proto->_instructions[ip];
                if(i.op != _OP_CLOSURE) continue;
                if(!UnitCode::extended || kind != U_ROOT || i._arg2 != 255 ||
                   i._arg1 < 0 || i._arg1 >= proto->_nfunctions ||
                   sq_type(proto->_functions[i._arg1]) != OT_FUNCPROTO) return false;
                auto *child = _funcproto(proto->_functions[i._arg1]);
                const auto *scan = SQByteScan::Get(child);
                if(!scan || scan->outer != 0 || scan->length_key >= 0 ||
                   child->_noutervalues != 1 || child->_outervalues[0]._type != otLOCAL ||
                   sq_type(child->_outervalues[0]._src) != OT_INTEGER) return false;
                SQInteger slot = _integer(child->_outervalues[0]._src);
                if(slot < 1 || slot >= i._arg0) return false;
                if(lowered.empty()) lowered.assign(proto->_instructions, proto->_instructions + proto->_ninstructions);
                lowered[ip] = SQInstruction(_OP_MOVE, i._arg0, slot);
            }
            if(lowered.empty()) return analysis.Build(proto->_instructions, proto->_ninstructions, proto->_stacksize);
            if(!analysis.Build(lowered.data(), proto->_ninstructions, proto->_stacksize)) return false;
            for(int ip = 0; ip < proto->_ninstructions; ++ip) {
                if(proto->_instructions[ip].op != _OP_CLOSURE) continue;
                for(int n = ip + 1; n < proto->_ninstructions; ++n) {
                    const auto &f = analysis.facts[n];
                    if(f.writes.test(lowered[ip]._arg1) || (f.target >= 0 && f.target <= ip)) return false;
                }
            }
            return true;
        }
        std::vector<std::vector<AType>> state;
        std::vector<SQInteger> arr_site_at; // per-ip arr site id or -1
        std::vector<SQInteger> tbl_site_at; // per-ip tbl site id or -1
    };

    static bool hasLocalClone(SQFunctionProto *p) {
        if(!p || p->_ninstructions > 512 || p->_nfunctions > 16) return false;
        for(int n = 0; n < p->_nfunctions; ++n) {
            if(sq_type(p->_functions[n]) != OT_FUNCPROTO) continue;
            auto *child = _funcproto(p->_functions[n]);
            if(child->_ninstructions > 128) continue;
            for(int ip = 0; ip < child->_ninstructions; ++ip)
                if(child->_instructions[ip].op == _OP_CLONE) return true;
        }
        return false;
    }

    static bool handle(AKind k) { return k == AK_OBJ || k == AK_ARR || k == AK_TBL; }

    void callees(const AType &fn, std::vector<SQInteger> &pending) const
    {
        switch(fn.kind) {
        case AK_PREP_CTOR:
            if(classes[fn.ref_id].ctor_unit >= 0) pending.push_back(classes[fn.ref_id].ctor_unit);
            break;
        case AK_PREP_METHOD:
            for(size_t k = 0; k < classes.size(); ++k)
                if(fn.mask & (1u << k)) pending.push_back(classes[k].method_unit.at(fn.str_lit));
            break;
        case AK_PREP_BASE: case AK_PREP_FREE: pending.push_back(fn.ref_id); break;
        default: break;
        }
    }

    // Examine the loop's transitive callees, excluding setup-only constructors.
    // A store through any alias counts as publication, even when the destination
    // may itself be local. This makes the cheap rewind deliberately conservative.
    SQInteger object_lifetime_header(bool &escapes, std::vector<SQInteger> *roots) const
    {
        if(classes.empty() || (!tbl_val_types.empty() && record_fields.empty())) return -1;
        const auto &root = units[0];
        SQInteger head = -1;
        for(SQInteger ip = 0; ip < root.proto->_ninstructions; ++ip) {
            auto edge = root.analysis.facts[ip].target;
            if(edge >= 0 && edge <= ip) {
                if(head >= 0) return -1;
                head = edge;
            }
        }
        if(head < 0 || root.state[head].empty() || !root.analysis.leaders[head]) return -1;
        // Save a rewind mark only on the unique fallthrough from the prefix.
        for(SQInteger ip = 0; ip < head; ++ip)
            if(root.analysis.facts[ip].target >= 0 || !root.analysis.facts[ip].fallthrough) return -1;
        bool creates = false;
        escapes = false;
        std::vector<bool> seen(units.size());
        std::vector<SQInteger> pending(1,0);
        while(!pending.empty()) {
            auto id = pending.back();
            pending.pop_back();
            if(seen[id]) continue;
            seen[id] = true;
            auto &u = units[id];
            for(SQInteger ip = id ? 0 : head; ip < u.proto->_ninstructions; ++ip) {
                auto &st = u.state[ip];
                if(st.empty()) continue;
                const auto &i = u.proto->_instructions[ip];
                if(i.op == _OP_NEWOBJ && i._arg3 == NOT_TABLE) creates = true;
                if(i.op == _OP_SET || i.op == _OP_NEWSLOT) escapes |= handle(st[i._arg3].kind);
                if(i.op == _OP_APPENDARRAY && i._arg2 == AAT_STACK) escapes |= handle(st[i._arg1].kind);
                if(i.op != _OP_CALL && i.op != _OP_TAILCALL) continue;
                const auto &fn = st[i._arg1];
                if(fn.kind == AK_PREP_CTOR) creates = true;
                if(fn.kind == AK_PREP_ARRAY_CTOR || fn.kind == AK_PREP_ARR) escapes = true;
                callees(fn,pending);
            }
        }
        if(!creates) return -1;
        for(SQInteger r = 0; r < root.proto->_stacksize; ++r) {
            if(!root.analysis.live_in[head].test(r)) continue;
            auto kind = root.state[head][r].kind;
            if(kind == AK_TBL || kind == AK_CONFLICT || kind == AK_UNSET) return -1;
            if(kind == AK_OBJ) {
                if(roots) roots->push_back(r);
                if(root.analysis.loop_written[head].test(r)) escapes = true;
            }
        }
        return head;
    }

    // An allocation in a loop may replace the last reference to a table.
    // Reuse its storage only when the previous instance cannot be observed.
    // Without scratch strings, keys can be borrowed. Otherwise the table
    // must be the sole owner of the saved key pages so we can rewind them.
    // Nested containers and escaping calls are excluded in either case.
    bool recycleTable(const ArenaUnit &u, SQInteger ip) const {
        if(units.size() != 1 || !classes.empty() || !arr_elem_types.empty() ||
           (text_storage && tbl_val_types.size() != 1) || !record_fields.empty()) return false;
        for(const auto &v : tbl_val_types)
            if(v.kind != AK_BOOL && v.kind != AK_INT && v.kind != AK_FLOAT) return false;
        for(SQInteger n = 0; n < u.proto->_ninstructions; ++n) {
            const auto &i = u.proto->_instructions[n];
            if(i.op == _OP_TAILCALL) return false;
            if(i.op == _OP_CALL && !u.state[n].empty()) {
                auto kind = u.state[n][i._arg1].kind;
                if(kind != AK_PREP_STRING_LEN && kind != AK_PREP_TABLE_LEN &&
                   kind != AK_PREP_TEXT) return false;
            }
        }
        for(SQInteger r = 0; r < u.proto->_stacksize; ++r) {
            if(!u.analysis.live_in[ip].test(r)) continue;
            auto &v = u.state[ip][r];
            if(v.kind == AK_UNSET || v.kind == AK_CONFLICT ||
               (v.kind == AK_TBL && (v.mask & (1u << u.tbl_site_at[ip])))) return false;
        }
        return true;
    }

    // A field key is resolved to a displacement at compile time. It needs
    // no runtime slot if that access is its only use in this basic block.
    static bool field_key(const ArenaUnit &u, SQInteger ip, SQInteger slot, bool fixed_records = false) {
        for(SQInteger n=ip+1; n<u.proto->_ninstructions && n<=ip+24; ++n) {
            if(u.analysis.leaders[n] || u.state[n].empty()) break;
            const auto &f = u.analysis.facts[n];
            if(f.reads.test(slot)) {
                if(n+1 >= u.proto->_ninstructions) return false;
                const auto &use = u.proto->_instructions[n];
                if(use.op == _OP_COMPARITH)
                    return use._arg2 == slot && u.state[n][(uint32_t)use._arg1>>16].kind == AK_OBJ &&
                        (f.kills.test(slot) || !u.analysis.live_in[n+1].test(slot));
                if(use.op == _OP_PREPCALL)
                    return use._arg1 == slot && use._arg2 != slot &&
                        (f.kills.test(slot) || !u.analysis.live_in[n+1].test(slot));
                // A fixed record resolves both the offset and the presence
                // bit at compile time. A dynamic table still needs the key.
                const bool store = use.op == _OP_SET || use.op == _OP_NEWSLOT;
                if(use.op != _OP_GET && use.op != _OP_EXISTS && !store) return false;
                if(use._arg2 != slot || use._arg1 == slot || (store && use._arg3 == slot)) return false;
                const auto receiver = u.state[n][use._arg1].kind;
                const bool resolved = (receiver == AK_OBJ && (use.op == _OP_GET || use.op == _OP_SET)) ||
                                      (fixed_records && receiver == AK_TBL && u.state[n][slot].str_lit);
                return resolved && (f.kills.test(slot) || !u.analysis.live_in[n+1].test(slot));
            }
            if(f.writes.test(slot)) break;
        }
        return false;
    }

    std::vector<ClassInfo> classes;
    std::vector<ArenaUnit> units;

    std::vector<AType> root_args, arr_elem_types, tbl_val_types;
    std::vector<SQJitArenaInput> inputs;
    SQObjectPtr record_body;
    int inputIndex(SQInteger parameter, const SQObjectPtr &key = SQObjectPtr(), bool captured = false) const {
        for(size_t k = 0; k < inputs.size(); ++k)
            if(inputs[k].source != SQJitArenaInput::Argument &&
               (inputs[k].source == SQJitArenaInput::CapturedMember) == captured &&
               inputs[k].parameter == parameter && sq_type(inputs[k].key) == sq_type(key) &&
               _rawval(inputs[k].key) == _rawval(key)) return (int)k;
        return -1;
    }
    // For a closed set of literal field names the backend can use one
    // fixed layout for all private tables. Zero in the header means absent,
    // independently of the field value (which may itself be null).
    struct RecordField {
        SQInteger index = -1;
        AType type;
    };
    std::map<SQString *, RecordField> record_fields;
    // A merged literal keeps its possible identities in AType::mask. Zero
    // with no str_lit means unknown, including a value obtained by iteration.
    std::vector<SQString *> key_literals;
    uint32_t literalMask(const AType &v) {
        if(!v.str_lit) return v.mask;
        if(!v.str_lit->_instringtable) return 0;
        size_t n = 0;
        while(n < key_literals.size() && key_literals[n] != v.str_lit) ++n;
        if(n == 32) return 0;
        if(n == key_literals.size()) key_literals.push_back(v.str_lit);
        return 1u << n;
    }
    template<typename F>
    bool eachKey(const AType &v, F visit) const {
        if(v.kind != AK_STR_LIT || v.str_lit || !v.mask) return visit(v.str_lit);
        for(size_t n = 0; n < key_literals.size(); ++n)
            if((v.mask & (1u << n)) && !visit(key_literals[n])) return false;
        return true;
    }
    std::vector<SQJitScalarBinding> func_bindings;
    std::vector<SQJitNumericBinding> num_bindings;
    std::map<SQClass *, SQJitClassBinding> base_bindings;
    std::map<SQInteger,std::vector<SQInteger>> initializers;
    void find_initializers();
    SQObjectPtr array_constructor;
    SQObjectPtr split_key;
    unsigned text_methods = 0;
    bool lookup_calls = false;
    bool text_storage = false;
    bool fixed_values = false;
    bool computed_keys = false;
    bool string_length = false, table_length = false;
    SQInteger max_fields = 0;
    SQInteger arr_del_flags = 0; // 1=append, 2=len, 4=sort, 8=pop, 16=clear
    AKind root_ret = AK_UNSET;
    bool uses_float = false;
    bool mixed_values = false;
    bool optional_fields = false;
    bool mixed_members = false;
    static bool optional_number(const AType &t) { return t.kind == AK_FLOAT && t.nullable; }
    static bool tagged_field(const AType &t) { return t.kind == AK_MIXED || optional_number(t); }
    // An implicit call can copy this to the argument window even when
    // the callee never inspects it. Allow only moves and the unused
    // receiver of a proven pure call. Reject all observable aliases.
    bool ignoresReceiver() const {
        const auto &u = units.front();
        for(SQInteger ip = 0; ip < u.proto->_ninstructions; ++ip) {
            const auto &f = u.analysis.facts[ip];
            if(f.writes.test(0)) return false;
            if(u.state[ip].empty()) continue;
            const auto &i = u.proto->_instructions[ip];
            for(SQInteger r = 0; r < u.proto->_stacksize; ++r) {
                if(!f.reads.test(r) || u.state[ip][r].kind != AK_ROOT) continue;
                if(i.op == _OP_MOVE || i.op == _OP_DMOVE) continue;
                if(i.op != _OP_CALL || i._arg2 != r) return false;
                const auto fn = u.state[ip][i._arg1].kind;
                if(fn != AK_PREP_LOOKUP && fn != AK_PREP_PREDICATE) return false;
            }
        }
        return true;
    }

    bool analyzeTemporary(bool &overwritten) const {
        overwritten = true;
        // A private loop can precede the first guaranteed overwrite. Follow
        // both successors until every path either replaces the temporary or
        // reaches a return. An empty foreach must take the exit edge here too.
        auto *p = units.front().proto;
        std::vector<bool> seen(p->_ninstructions);
        std::vector<SQInteger> pending(1, 0);
        while(!pending.empty()) {
            SQInteger ip = pending.back();
            pending.pop_back();
            if(ip < 0 || ip >= p->_ninstructions || units[0].state[ip].empty()) return false;
            if(seen[ip]) continue;
            seen[ip] = true;
            const auto &i = p->_instructions[ip];
            if(i.op == _OP_PREPCALL || i.op == _OP_JCMP ||
               (i.op == _OP_PREPCALLK && units[0].state[ip][i._arg2].kind != AK_ARR)) continue;
            const auto &facts = units[0].analysis.facts[ip];
            if(i.op == _OP_TAILCALL || (!facts.fallthrough && facts.target < 0)) {
                overwritten = false;
                break;
            }
            if(facts.target >= 0) pending.push_back(facts.target);
            if(facts.fallthrough) pending.push_back(ip+1);
        }
        return true;
    }
    SQInteger text_checkpoint(const ArenaUnit &unit) const;
    bool Analyze(SQFunctionProto *p, SQObjectPtr *stack, SQClosure *closure,
                 SQJitNative *native, SQJitCompileAttempt &attempt, bool scalar = false,
                 bool extended_records = false, bool tag_members = false, bool project_inputs = false);
};

// One checkpoint per invocation. Choose the last loop, with no backedge
// into the setup code. A borrowed value live on entry must be invariant,
// and no operation in the loop may retain a new view in a container.
template<class UnitCode>
SQInteger SQJitArenaPlan<UnitCode>::text_checkpoint(const ArenaUnit &unit) const
{
    if(!text_storage || units.size() != 1 || !classes.empty() || mixed_values) return -1;
    const auto &a = unit.analysis;
    auto *p = unit.proto;
    SQInteger end = p->_ninstructions-1;
    while(end >= 0 && (a.facts[end].target < 0 || a.facts[end].target >= end)) --end;
    if(end < 0 || p->_instructions[end].op != _OP_JMP) return -1;
    const auto head = a.facts[end].target;
    if(unit.state[head].empty()) return -1;
    SQInteger checkpoint = head;
    bool need_rewind = false;
    for(SQInteger r = 0; r < p->_stacksize; ++r) {
        if(!a.live_in[head].test(r)) continue;
        const auto kind = unit.state[head][r].kind;
        if(kind == AK_UNSET || kind == AK_CONFLICT) return -1;
        if((kind != AK_VIEW && kind != AK_PARTS) || !a.loop_written[head].test(r)) continue;
        // A batch can survive multiple trips around the loop. Rewind when
        // fetching the next input only if no register or private container
        // can still hold a view into the previous batch.
        if(!(text_methods & (1u << TEXT_STRING_SPLIT)) ||
           !arr_elem_types.empty() || !tbl_val_types.empty()) return -1;
        SQInteger found = -1;
        for(SQInteger ip = head; ip < end; ++ip) {
            if(p->_instructions[ip].op != _OP_GETOUTER || unit.state[ip].empty()) continue;
            bool safe = true;
            for(SQInteger slot = 0; slot < p->_stacksize; ++slot) {
                if(!a.live_in[ip].test(slot)) continue;
                const auto k = unit.state[ip][slot].kind;
                if((k < AK_NULL || k > AK_BOOL) && k != AK_ROOT && k != AK_STR_LIT && k != AK_INPUT) {
                    safe = false;
                    break;
                }
            }
            if(safe) { found = ip; break; }
        }
        if(found < 0) return -1;
        if(need_rewind && checkpoint != found) return -1;
        checkpoint = found;
        need_rewind = true;
    }
    for(SQInteger ip = 0; ip <= end; ++ip) {
        const auto &f = a.facts[ip];
        if(ip < head) {
            if(f.target > head && f.target <= end) return -1;
            continue;
        }
        if(f.target >= 0 && f.target < head) return -1;
        if(!(f.effects & SQ_BC_MUTATE) || unit.state[ip].empty()) continue;
        const auto &i = p->_instructions[ip];
        if(i.op == _OP_CALL || i.op == _OP_TAILCALL) {
            auto fn = unit.state[ip][i._arg1].kind;
            if(fn != AK_PREP_TEXT && fn != AK_PREP_STRING_LEN && fn != AK_PREP_TABLE_LEN) return -1;
        } else if(i.op == _OP_SET || i.op == _OP_NEWSLOT) {
            // Inserted keys have separate storage. Values do not.
            auto val = unit.state[ip][i._arg3].kind;
            if(val < AK_NULL || val > AK_BOOL) return -1;
        } else if(i.op != _OP_DELETE) return -1;
    }
    return checkpoint;
}

// A constructor consisting only of direct parameter stores has no
// observable intermediate state. Initialize each field exactly once from
// the caller's arguments or its declared default, without a private call.
template<class UnitCode>
void SQJitArenaPlan<UnitCode>::find_initializers()
{
    for(size_t k=0; k<classes.size(); ++k) {
        const auto &ci=classes[k];
        if(ci.ctor_unit<0) continue;
        const auto &u=units[ci.ctor_unit];
        auto *p=u.proto;
        std::vector<SQInteger> fields(ci.field_types.size(),-1);
        for(SQInteger ip=0; ip<p->_ninstructions; ++ip) {
            if(u.state[ip].empty()) break;
            const auto &i=p->_instructions[ip];
            if(i.op==_OP_RETURN) {
                if(i._arg0==255) initializers.emplace(k,std::move(fields));
                break;
            }
            if(i.op==_OP_LINE) continue;
            if(i.op==_OP_LOAD || i.op==_OP_DLOAD) {
                if(i._arg0<p->_nparameters || (i.op==_OP_DLOAD && i._arg2<p->_nparameters)) break;
                continue;
            }
            if(i.op!=_OP_SET || i._arg0!=255 || i._arg1!=0 || i._arg3==0 || i._arg3>=p->_nparameters) break;
            auto key=u.state[ip][i._arg2].str_lit;
            auto it=ci.field_map.find(key);
            if(!key || it==ci.field_map.end() || tagged_field(ci.field_types[it->second])) break;
            fields[it->second]=i._arg3;
        }
    }
}

template<class UnitCode>
bool SQJitArenaPlan<UnitCode>::Analyze(SQFunctionProto *p, SQObjectPtr *stack, SQClosure *closure,
                                     SQJitNative *native, SQJitCompileAttempt &attempt, bool scalar,
                                     bool extended_records, bool tag_members, bool project_inputs)
{
    if(!p || !stack || !native || !closure || closure->_env || sq_type(stack[0]) != OT_TABLE) return false;
    if(p->_bgenerator || p->_varparams || p->_ndefaultparams) return false;
    if(p->_noutervalues && (!project_inputs || closure->_function != p)) return false;
    if(p->_ninstructions <= 0 || p->_ninstructions > 512 || p->_stacksize <= 0 || p->_stacksize > 128) return false;
    if(p->_nparameters < 1 || p->_nparameters > 8 || p->_nparameters > p->_stacksize) return false;

    // Do not install a specialization that already fails its root guard.
    auto same_root = [&](SQClosure *fn) {
        return fn->_root && sq_type(fn->_root->_obj) == OT_TABLE &&
            _table(fn->_root->_obj) == _table(stack[0]);
    };
    if(UnitCode::extended && !same_root(closure)) return false;

    // Avoid full analysis of ordinary scalar functions. The x64 emitter
    // also handles private arrays and strings passed between helper units.
    // Keep tagged values private to roots with ordinary indexed access
    // and checked array constructors. No calls can observe this layout.
    bool allow_mixed = UnitCode::extended;
    bool saw_fill = false, copies = false, captured_call = false, membership = false;
    bool saw_class_ref = false, saw_container = false, saw_text = false, saw_foreach = false;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        const auto &i = p->_instructions[ip];
        if(project_inputs && p->_noutervalues && i.op == _OP_CALL) captured_call = true;
        if(project_inputs && p->_noutervalues && i.op == _OP_EXISTS) membership = true;
        if(i.op == _OP_FOREACH) saw_foreach = true;
        if(i.op == _OP_CLONE) copies = true;
        if(i.op == _OP_NEWOBJ || i.op == _OP_APPENDARRAY || i.op == _OP_PREPCALL ||
           i.op == _OP_FOREACH || i.op == _OP_INC || i.op == _OP_PINC || i.op == _OP_COMPARITH ||
           i.op == _OP_TAILCALL || (i.op == _OP_GETK && i._arg2 == 0)) allow_mixed = false;
        if(UnitCode::extended && i.op == _OP_NEWOBJ && i._arg3 != NOT_CLASS) saw_container = true;
        if(UnitCode::extended && i.op == _OP_PREPCALLK && i._arg2 != 0) saw_text = true;
        if((i.op == _OP_PREPCALLK || i.op == _OP_GETK) && i._arg2 == 0 &&
           i._arg1 >= 0 && i._arg1 < p->_nliterals && sq_type(p->_literals[i._arg1]) == OT_STRING) {
            SQObjectPtr val;
            if(!_table(stack[0])->GetRaw(p->_literals[i._arg1], val)) continue;
            if(UnitCode::extended && sq_type(val) == OT_NATIVECLOSURE &&
               sq_nativeclosure_is_base_array(_nativeclosure(val))) saw_fill = saw_container = true;
            else allow_mixed = false;
            if(sq_type(val) == OT_CLASS) {
                saw_class_ref = true;
                if(!UnitCode::extended) break;
            }
        }
    }
    if(!scalar && !saw_class_ref && !saw_container && !saw_text && !captured_call && !membership) return false;

    if(captured_call && UnitCode::extended) {
        SQJitArenaInput guard;
        if(SQJitRecord().lower(p, closure, record_body, guard)) {
            inputs.push_back(guard);
            p = _funcproto(record_body);
        }
    }

    allow_mixed &= saw_fill && !saw_class_ref && !saw_text;
    AKind table_keys[16] = {};
    bool records = UnitCode::extended;
    auto table_key = [&](const AType &table, AKind key, SQString *name = nullptr) {
        // An unknown key, iteration, deletion or delegate call through any
        // alias requires ordinary tables throughout this compilation.
        if(!name) records = false;
        if(records) {
            auto &field = record_fields[name];
            if(field.index < 0) field.index = (SQInteger)record_fields.size()-1;
            if(record_fields.size() > 32) records = false;
        }
        if(key != AK_INT && !(UnitCode::extended && key == AK_STR_LIT)) return false;
        // A handle and an integer can have identical bits. Every access to
        // any alias of a given allocation must use the same key type.
        for(size_t site = 0; site < tbl_val_types.size(); ++site) {
            if(!(table.mask & (1u << site))) continue;
            if(table_keys[site] != AK_UNSET && table_keys[site] != key) return false;
            table_keys[site] = key;
        }
        return true;
    };

    auto make_scalar = [](AKind k) -> AType { AType t; t.kind = k; return t; };
    auto element_type = [&](const AType &parts) {
        auto item = make_scalar(parts.mask ? AK_PARTS : AK_VIEW);
        if(parts.mask) item.mask = parts.mask - 1;
        return item;
    };
    auto make_obj = [](uint32_t m, bool nul = false) -> AType { AType t; t.kind = AK_OBJ; t.mask = m; t.nullable = nul; return t; };
    auto make_arr = [](uint32_t m, bool nul = false) -> AType { AType t; t.kind = AK_ARR; t.mask = m; t.nullable = nul; return t; };
    auto make_tbl = [](uint32_t m, bool nul = false) -> AType { AType t; t.kind = AK_TBL; t.mask = m; t.nullable = nul; return t; };

    const bool allow_optional = UnitCode::extended && saw_class_ref;
    const bool allow_members = tag_members && allow_optional;
    auto merge_type = [&](AType &dst, const AType &src) -> bool {
        if(src.kind == AK_UNSET) return false;
        if(dst.kind == AK_UNSET) { dst = src; return true; }
        if(dst == src) return false;
        if(dst.kind == AK_CONFLICT) return false;
        if(UnitCode::extended && is_text(dst.kind) && is_text(src.kind) &&
           (dst.kind == AK_VIEW || src.kind == AK_VIEW)) {
            bool nullable = dst.nullable || src.nullable;
            if(dst.kind == AK_VIEW && dst.nullable == nullable) return false;
            dst = make_scalar(AK_VIEW);
            dst.nullable = nullable;
            return true;
        }
        if(UnitCode::extended && dst.kind == AK_STR_LIT && src.kind == AK_STR_LIT) {
            uint32_t merged = 0;
            if(extended_records) {
                const uint32_t a = literalMask(dst), b = literalMask(src);
                if(a && b) merged = a | b;
            }
            bool widened = dst.str_lit != nullptr || dst.mask != merged;
            dst.str_lit = nullptr;
            dst.mask = merged;
            return widened;
        }
        if(src.kind == AK_CONFLICT) { dst.kind = AK_CONFLICT; return true; }
        auto number = [](AKind k) { return k == AK_INT || k == AK_FLOAT || k == AK_NULL || k == AK_MIXED; };
        // A tagged parameter or field can propagate to its consumers. Do
        // not invent a tag when two ordinary numeric paths meet at a join.
        if(allow_members && (dst.kind == AK_MIXED || src.kind == AK_MIXED) &&
           number(dst.kind) && number(src.kind) && dst.kind != AK_NULL && src.kind != AK_NULL &&
           !dst.nullable && !src.nullable) {
            if(dst.kind == AK_MIXED) return false;
            dst = make_scalar(AK_MIXED);
            return true;
        }
        if(allow_mixed && number(dst.kind) && number(src.kind) && !dst.nullable && !src.nullable) {
            if(dst.kind == AK_MIXED) return false;
            dst = make_scalar(AK_MIXED);
            return true;
        }
        if(allow_optional && (dst.kind == AK_FLOAT || src.kind == AK_FLOAT) &&
           (dst.kind == AK_NULL || dst.kind == AK_FLOAT) && (src.kind == AK_NULL || src.kind == AK_FLOAT)) {
            if(optional_number(dst)) return false;
            dst = make_scalar(AK_FLOAT);
            dst.nullable = true;
            return true;
        }
        if(dst.kind == AK_PARTS && src.kind == AK_PARTS) {
            if(dst.mask != src.mask) { dst.kind = AK_CONFLICT; return true; }
            if(dst.nullable || !src.nullable) return false;
            dst.nullable = true;
            return true;
        }
        auto can_be_null = [](AKind k) {
            return k == AK_OBJ || k == AK_ARR || k == AK_TBL || k == AK_PARTS || k == AK_VIEW;
        };
        if(dst.kind == AK_NULL && can_be_null(src.kind)) {
            dst = src; dst.nullable = true; return true;
        }
        if(src.kind == AK_NULL && can_be_null(dst.kind)) {
            if(!dst.nullable) { dst.nullable = true; return true; }
            return false;
        }
        if(dst.kind == AK_OBJ && src.kind == AK_OBJ) {
            uint32_t nm = dst.mask | src.mask;
            bool nn = dst.nullable || src.nullable;
            if(nm != dst.mask || nn != dst.nullable) { dst.mask = nm; dst.nullable = nn; return true; }
            return false;
        }
        if(dst.kind == AK_ARR && src.kind == AK_ARR) {
            uint32_t nm = dst.mask | src.mask;
            bool nn = dst.nullable || src.nullable;
            if(nm != dst.mask || nn != dst.nullable) { dst.mask = nm; dst.nullable = nn; return true; }
            return false;
        }
        if(dst.kind == AK_TBL && src.kind == AK_TBL) {
            uint32_t nm = dst.mask | src.mask;
            bool nn = dst.nullable || src.nullable;
            if(nm != dst.mask || nn != dst.nullable) { dst.mask = nm; dst.nullable = nn; return true; }
            return false;
        }
        if(dst.kind == AK_PREP_METHOD && src.kind == AK_PREP_METHOD && dst.str_lit == src.str_lit) {
            uint32_t nm = dst.mask | src.mask;
            if(nm != dst.mask) { dst.mask = nm; return true; }
            return false;
        }
        dst.kind = AK_CONFLICT;
        return true;
    };

    // Only assignments to private fields and calls to known methods
    // introduce a new tagged representation. A mixed return would need
    // another result register, so it is rejected after convergence.
    auto merge_member = [&](AType &dst, const AType &src) {
        // Literal strings use nonzero pointers. Guard each field load
        // before treating an initially null slot as a string.
        if(UnitCode::extended && dst.kind == AK_NULL && src.kind == AK_STR_LIT) {
            dst = src;
            return true;
        }
        if(allow_members && !dst.nullable && !src.nullable &&
           ((dst.kind == AK_INT && src.kind == AK_FLOAT) ||
            (dst.kind == AK_FLOAT && src.kind == AK_INT))) {
            dst = make_scalar(AK_MIXED);
            mixed_members = true;
            return true;
        }
        return merge_type(dst, src);
    };

    // A projected parameter is a compile-time name, never a VM pointer in
    // native code. Check every use before propagating types through the CFG.
    root_args.resize(p->_nparameters);
    root_args[0] = make_scalar(AK_ROOT);
    for(SQInteger i = 1; i < p->_nparameters; ++i) {
        auto t = sq_type(stack[i]);
        if(t == OT_INTEGER) root_args[i] = make_scalar(AK_INT);
        else if(UnitCode::extended && !scalar && saw_foreach && t == OT_ARRAY && p == closure->_function) {
            const auto depth = SQJitArenaInput::arrayDepth(stack[i]);
            if(!depth) return false;
            inputs.push_back({i, SQObjectPtr(), t, depth, SQJitArenaInput::Argument, {}});
            root_args[i] = make_scalar(AK_PARTS);
            root_args[i].mask = depth - 1;
        }
        else if(project_inputs && t == OT_TABLE) root_args[i] = make_scalar(AK_INPUT);
        else if(UnitCode::extended && t == OT_STRING) root_args[i] = make_scalar(AK_VIEW);
        else if(t == OT_FLOAT) { root_args[i] = make_scalar(AK_FLOAT); uses_float = true; }
        else if(t == OT_BOOL) root_args[i] = make_scalar(AK_BOOL);
        else return false;
    }

    classes.reserve(16);
    units.reserve(48);
    std::map<SQClosure *, SQInteger> free_func_map; // closure -> unit_id
    arr_elem_types.reserve(32);
    tbl_val_types.reserve(16);
    bool retry_transient = false;

    auto add_num_binding = [&](const SQObjectPtr &key, SQInteger kind) {
        for(const auto &nb : num_bindings) {
            if(nb.kind == kind && sq_type(nb.key) == sq_type(key) && _rawval(nb.key) == _rawval(key)) return;
        }
        SQJitNumericBinding nb; nb.kind = kind; nb.key = key;
        num_bindings.push_back(nb);
    };

    auto init_unit = [&](UnitKind kind, SQFunctionProto *up, SQClosure *uclo, SQInteger owner_k, SQString *mname) -> SQInteger {
        if(!up || up->_nparameters < 1 || up->_nparameters > up->_stacksize || up->_bgenerator || up->_varparams ||
           up->_ndefaultparams || (up->_noutervalues && kind != U_ROOT)) return -1;
        if(up->_ninstructions <= 0 || up->_ninstructions > 512 || up->_stacksize <= 0 || up->_stacksize > 128) return -1;
        if(units.size() >= 48) return -1;
        ArenaUnit u;
        u.kind = kind;
        u.proto = up;
        u.closure = uclo;
        u.owner_klass = owner_k;
        u.method_name = mname;
        u.param_types.resize(up->_nparameters);
        if(!u.analyzeCode()) return -1;
        u.state.resize(up->_ninstructions);
        u.arr_site_at.assign(up->_ninstructions, -1);
        u.tbl_site_at.assign(up->_ninstructions, -1);
        for(SQInteger ip = 0; ip < up->_ninstructions; ++ip) {
            const auto &i = up->_instructions[ip];
            if((i.op == _OP_LOAD || i.op == _OP_DLOAD ||
                ((i.op == _OP_EQ || i.op == _OP_NE) && i._arg3)) &&
                (i._arg1 < 0 || i._arg1 >= up->_nliterals)) return -1;
            if(u.analysis.facts[ip].writes.test(0)) return -1;
            if((i.op == _OP_PREPCALL || i.op == _OP_PREPCALLK) && i._arg0 == i._arg3) return -1;
            if(i.op == _OP_DLOAD && i._arg3 >= up->_nliterals) return -1;
            if(i.op == _OP_APPENDARRAY && i._arg2 == AAT_LITERAL &&
                (i._arg1 < 0 || i._arg1 >= up->_nliterals)) return -1;
            if(i.op == _OP_CMP && i._arg3 == CMP_3W) return -1;
            if((i.op == _OP_CALL || i.op == _OP_TAILCALL) && !i._arg3) return -1;
            if(i.op == _OP_FOREACH) {
                if(!UnitCode::extended || ip == 0 || ip + 2 >= up->_ninstructions) return -1;
                const auto &init = up->_instructions[ip-1], &post = up->_instructions[ip+1];
                if(init.op != _OP_LOADNULLS || init._arg0 != i._arg2 || init._arg1 != 3 ||
                   post.op != _OP_POSTFOREACH || post._arg0 != i._arg0 || post._arg1 != i._arg1 ||
                   post._arg2 != i._arg2 || (i._arg0 >= i._arg2 && i._arg0 <= i._arg2+2)) return -1;
                auto exit = u.analysis.facts[ip].target;
                if(exit < ip + 2 || exit >= up->_ninstructions) return -1;
                // Exhaustion leaves the previous pair intact, including
                // initial nulls. Never assign a scalar type to that exit.
                for(int n = 0; n < 3; ++n)
                    if(u.analysis.live_in[exit].test(i._arg2+n)) return -1;
                for(const auto &f : u.analysis.facts) if(f.target == ip+1) return -1;
            }
            if(i.op == _OP_POSTFOREACH && (!ip || up->_instructions[ip-1].op != _OP_FOREACH)) return -1;
            if(i.op == _OP_NEWOBJ && i._arg3 == NOT_ARRAY) {
                if(arr_elem_types.size() >= 32) return -1;
                u.arr_site_at[ip] = (SQInteger)arr_elem_types.size();
                arr_elem_types.push_back(AType());
            } else if(i.op == _OP_NEWOBJ && i._arg3 == NOT_TABLE) {
                if(tbl_val_types.size() >= 16) return -1;
                u.tbl_site_at[ip] = (SQInteger)tbl_val_types.size();
                tbl_val_types.push_back(AType());
            }
        }
        units.push_back(std::move(u));
        return (SQInteger)units.size() - 1;
    };

    auto get_or_bind_class = [&](SQClass *c, const SQObjectPtr &key) -> SQInteger {
        if(!c) return -1;
        if(!c->_locked) { retry_transient = true; return -1; }
        for(size_t k = 0; k < classes.size(); ++k) {
            // A second root name could be rebound independently.
            if(classes[k].cls == c)
                return _rawval(classes[k].binding.key) == _rawval(key) ? (SQInteger)k : -1;
        }
        if(classes.size() >= 16) return -1;
        ClassInfo ci;
        ci.cls = c;
        if(!arena_snapshot_class(c, key, ci.binding, extended_records)) return -1;
        ci.field_types.resize(ci.binding.fields.size());
        for(size_t f = 0; f < ci.binding.fields.size(); ++f) {
            ci.field_map[_string(ci.binding.fields[f])] = (SQInteger)f;
            auto dt = sq_type(ci.binding.defaults[f]);
            if(dt == OT_INTEGER) ci.field_types[f] = make_scalar(AK_INT);
            else if(dt == OT_FLOAT) { ci.field_types[f] = make_scalar(AK_FLOAT); uses_float = true; }
            else if(dt == OT_BOOL) ci.field_types[f] = make_scalar(AK_BOOL);
            else if(dt == OT_STRING) {
                ci.field_types[f] = make_scalar(AK_STR_LIT);
                ci.field_types[f].str_lit = _string(ci.binding.defaults[f]);
            }
            else ci.field_types[f] = make_scalar(AK_NULL);
        }
        SQInteger kid = (SQInteger)classes.size();
        classes.push_back(std::move(ci));
        if(c->_constructoridx >= 0) {
            const auto &cv = c->_methods[c->_constructoridx].val;
            if(sq_type(cv) != OT_CLOSURE || _closure(cv)->_env) return -1;
            SQInteger uid = init_unit(U_CTOR, _closure(cv)->_function, _closure(cv), kid, nullptr);
            if(uid < 0) return -1;
            units[uid].param_types[0] = make_obj(1u << kid, false);
            classes[kid].ctor_unit = uid;
        }
        return kid;
    };

    auto get_or_bind_method = [&](SQInteger kid, SQString *mname) -> SQInteger {
        auto &ci = classes[kid];
        auto it = ci.method_unit.find(mname);
        if(it != ci.method_unit.end()) return it->second;
        SQObjectPtr key(mname);
        auto *slot = ci.cls->_members->GetRawSlot(key);
        if(!slot || !_ismethod(*slot)) return -1;
        SQInteger midx = _member_idx(*slot);
        if(midx < 0 || midx >= (SQInteger)ci.cls->_methods.size()) return -1;
        const auto &mv = ci.cls->_methods[midx].val;
        if(sq_type(mv) != OT_CLOSURE || _closure(mv)->_env) return -1;
        SQInteger uid = init_unit(U_METHOD, _closure(mv)->_function, _closure(mv), kid, mname);
        if(uid < 0) return -1;
        units[uid].param_types[0] = make_obj(1u << kid, false);
        ci.method_unit[mname] = uid;
        return uid;
    };

    // Bind a base method by lexical home class, while specializing its
    // field reads and virtual calls for the actual receiver.
    auto bind_base_method = [&](ArenaUnit &caller, const SQObjectPtr &key) -> SQInteger {
        auto *base = caller.closure->_base;
        auto found = caller.base_methods.find(_string(key));
        if(found != caller.base_methods.end()) return found->second;
        if(!base_bindings.count(base) &&
           !arena_snapshot_class(base, SQObjectPtr(), base_bindings[base], extended_records)) return -1;
        auto *slot = base->_members->GetRawSlot(key);
        if(!slot || !_ismethod(*slot) || _member_idx(*slot) >= (SQInteger)base->_methods.size()) return -1;
        const auto &body = base->_methods[_member_idx(*slot)].val;
        if(sq_type(body) != OT_CLOSURE || _closure(body)->_env) return -1;
        SQInteger id = init_unit(U_METHOD, _closure(body)->_function, _closure(body), caller.owner_klass, _string(key));
        if(id < 0) return -1;
        units[id].param_types[0] = make_obj(1u << caller.owner_klass);
        caller.base_methods[_string(key)] = id;
        return id;
    };

    auto get_or_bind_free = [&](const SQObjectPtr &key, SQClosure *fc) -> SQInteger {
        if(!fc || fc->_env || (UnitCode::extended && !same_root(fc))) return -1;
        auto it = free_func_map.find(fc);
        SQInteger uid;
        if(it != free_func_map.end()) uid = it->second;
        else {
            uid = init_unit(U_FREE, fc->_function, fc, -1, nullptr);
            if(uid < 0) return -1;
            units[uid].param_types[0] = make_scalar(AK_ROOT);
            free_func_map[fc] = uid;
        }
        // Share the body, but guard each distinct lookup key.
        SQJitScalarBinding sb;
        sb.key = key;
        sb.target = SQObjectPtr(fc->GetWeakRef(OT_CLOSURE));
        bool dup = false;
        for(const auto &ex : func_bindings) {
            if(sq_type(ex.key) == sq_type(key) && _rawval(ex.key) == _rawval(key)) { dup = true; break; }
        }
        if(!dup) func_bindings.push_back(sb);
        return uid;
    };

    auto record_root_fallback = [&](SQInteger owner_k, SQClosure *mclo, const SQObjectPtr &key) -> bool {
        if(owner_k < 0 || !mclo || !mclo->_root) return false;
        SQClass *c = classes[owner_k].cls;
        SQObjectPtr shadow;
        if(sq_type(c->_metamethods[MT_GET]) != OT_NULL) return false;
        if(_table(p->_sharedstate->_instance_default_delegate)->Get(key, shadow)) return false;
        if(c->_members->GetRawSlot(key)) return false;
        if(sq_type(mclo->_root->_obj) != sq_type(stack[0]) || _rawval(mclo->_root->_obj) != _rawval(stack[0])) return false;
        auto &b = classes[owner_k].binding;
        SQObjectPtr mwr(mclo->GetWeakRef(OT_CLOSURE));
        for(size_t i = 0; i < b.root_keys.size(); ++i) {
            if(sq_type(b.root_keys[i]) == sq_type(key) && _rawval(b.root_keys[i]) == _rawval(key) &&
               _rawval(b.root_methods[i]) == _rawval(mwr)) return true;
        }
        b.root_keys.push_back(key);
        b.root_methods.push_back(mwr);
        return true;
    };

    // Initialize root unit (unit 0).
    SQInteger root_uid = init_unit(U_ROOT, p, closure, -1, nullptr);
    if(root_uid < 0) return false;
    units[0].param_types = root_args;
    for(SQInteger k = 1; k < p->_nparameters; ++k) {
        if(root_args[k].kind != AK_INPUT) continue;
        for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
            const auto &f = units[0].analysis.facts[ip];
            const auto &i = p->_instructions[ip];
            if(f.writes.test(k)) return false;
            if(!f.reads.test(k)) continue;
            if(i.op == _OP_GETK && i._arg2 == k) continue;
            if(i.op == _OP_GET && i._arg1 == k && i._arg2 != k) continue;
            return false;
        }
    }

    auto input_type = [&](SQInteger parameter, const SQObjectPtr &key, AType &out, bool captured) {
        const SQObjectPtr *object;
        if(captured) {
            if(parameter < 0 || parameter >= p->_noutervalues) return false;
            const auto &cell = closure->_outervalues[parameter];
            if(sq_type(cell) != OT_OUTER) return false;
            object = _outer(cell)->_valptr;
        } else {
            if(parameter < 1 || parameter >= p->_nparameters || root_args[parameter].kind != AK_INPUT) return false;
            object = &stack[parameter];
        }
        if(!object || sq_type(*object) != OT_TABLE) return false;
        auto *v = _table(*object)->GetRawSlot(key);
        if(!v) return false;
        const auto type = sq_type(*v);
        if(type != OT_INTEGER && type != OT_FLOAT && type != OT_BOOL) return false;
        if(inputIndex(parameter, key, captured) < 0) {
            if(inputs.size() >= SQJitArenaInput::Limit) return false;
            inputs.push_back({parameter, key, type, 0, captured ? SQJitArenaInput::CapturedMember : SQJitArenaInput::Member, {}});
        }
        if(type == OT_FLOAT) uses_float = true;
        out = make_scalar(type == OT_INTEGER ? AK_INT : type == OT_FLOAT ? AK_FLOAT : AK_BOOL);
        return true;
    };

    // Global fixed-point type inference across all reachable units.
    bool changed = true;
    bool hard_fail = false;
    bool stores_views = false;
    auto table_store = [&](const AType &recv, const AType &key, const AType &value) {
        // Views have the same key domain as literal strings. A write
        // through any alias requires content-based lookup throughout.
        if(key.kind == AK_VIEW) computed_keys = true;
        // Input views live for the entire invocation. Check for scratch
        // allocations after convergence, including writes through aliases.
        if(value.kind == AK_VIEW) stores_views = true;
        if(value.kind != AK_INT && value.kind != AK_BOOL && value.kind != AK_NULL &&
           value.kind != AK_TBL && value.kind != AK_OBJ &&
           !(extended_records && (value.kind == AK_ARR || value.kind == AK_FIXED || is_text(value.kind))))
            records = false;
        if(!eachKey(key, [&](SQString *name) {
            if(!table_key(recv, key.kind == AK_VIEW ? AK_STR_LIT : key.kind, name)) return false;
            if(records && merge_type(record_fields.at(name).type, value)) changed = true;
            return true;
        })) return false;
        for(size_t site = 0; site < tbl_val_types.size(); ++site)
            if((recv.mask & (1u << site)) && merge_type(tbl_val_types[site], value)) changed = true;
        return true;
    };
    auto table_load = [&](const AType &recv, SQString *key) {
        AType result;
        for(size_t site = 0; site < tbl_val_types.size(); ++site) {
            if(!(recv.mask & (1u << site))) continue;
            const auto &type = tbl_val_types[site];
            // Keep the ordinary per-site result for homogeneous tables.
            // Only the literal layout can safely read heterogeneous fields.
            merge_type(result, records && type.kind == AK_CONFLICT ? record_fields.at(key).type : type);
        }
        return result;
    };
    auto load_keys = [&](const AType &recv, const AType &key, AType &out) {
        out = AType();
        return eachKey(key, [&](SQString *name) {
            if(!table_key(recv, key.kind == AK_VIEW ? AK_STR_LIT : key.kind, name)) return false;
            merge_type(out, table_load(recv, name));
            return true;
        });
    };
    for(unsigned iter = 0; changed && !hard_fail && iter < 64; ++iter) {
        changed = false;
        for(size_t uid = 0; uid < units.size() && !hard_fail; ++uid) {
            auto &u = units[uid];
            SQFunctionProto *up = u.proto;
            if(allow_mixed || allow_optional) u.promotions.clear();
            // Seed entry state from param_types.
            if(u.state[0].empty()) {
                u.state[0].resize(up->_stacksize);
                changed = true;
            }
            for(SQInteger k = 0; k < up->_nparameters; ++k) {
                if(merge_type(u.state[0][k], u.param_types[k])) changed = true;
            }
            for(SQInteger ip = 0; ip < up->_ninstructions && !hard_fail; ++ip) {
                if(u.state[ip].empty()) continue;
                const auto &i = up->_instructions[ip];
                const auto &f = u.analysis.facts[ip];
                if(f.target >= up->_ninstructions) { hard_fail = true; break; }
                std::vector<AType> out = u.state[ip];
                for(SQInteger r = 0; r < up->_stacksize; ++r) {
                    if(f.writes.test(r)) out[r] = AType();
                }

                // A missing find or lookup result replays in the VM before any numeric
                // use or copy. Values derived from a hit may legitimately be
                // -1, so never propagate the null sentinel through those uses.
                auto operand = [&](SQInteger slot) {
                    auto t = u.state[ip][slot];
                    if(t.kind == AK_INT) t.nullable = false;
                    return t;
                };
                auto lit_type = [&](SQInteger lidx) -> AType {
                    if(lidx < 0 || lidx >= up->_nliterals) return make_scalar(AK_CONFLICT);
                    const auto &lv = up->_literals[lidx];
                    auto t = sq_type(lv);
                    if(t == OT_INTEGER) return make_scalar(AK_INT);
                    if(t == OT_FLOAT) { uses_float = true; return make_scalar(AK_FLOAT); }
                    if(t == OT_BOOL) return make_scalar(AK_BOOL);
                    if(t == OT_NULL) return make_scalar(AK_NULL);
                    if(t == OT_STRING) { AType a; a.kind = AK_STR_LIT; a.str_lit = _string(lv); return a; }
                    return make_scalar(AK_CONFLICT);
                };

                switch(i.op) {
                case _OP_THROW:
                    // Projected inputs are read-only. On an error the VM
                    // replays the call and constructs the original exception.
                    // Let ordinary graph loops retain their specialised entries.
                    if(!UnitCode::extended || (u.kind == U_ROOT && !captured_call)) return false;
                    break;
                case _OP_LINE:
                case _OP_JMP:
                    break;
                case SQJIT_OP_CELL_SET: {
                    // Only the private closure pass can replace captured
                    // integer cells. All possible destinations remain live.
                    if(!scalar || up != p || up == closure->_function || i._arg3 > 8 ||
                       operand(i._arg0).kind != AK_INT || operand(i._arg1).kind != AK_INT) return false;
                    for(int n = i._arg2; n < i._arg2+i._arg3; ++n) {
                        if(operand(n).kind != AK_INT) return false;
                        out[n] = make_scalar(AK_INT);
                    }
                    break;
                }
                case SQJIT_OP_MATH: case SQJIT_OP_TOFLOAT: {
                    // Only the guarded scalar lowering passes can introduce
                    // internal numeric instructions. Never accept them in a VM body.
                    if(!scalar || up != p || up == closure->_function) return false;
                    auto number = [&](int slot) {
                        auto k = u.state[ip][slot].kind;
                        return k == AK_INT || k == AK_FLOAT || k == AK_UNSET;
                    };
                    if(!number(i._arg1) || (i.op == SQJIT_OP_MATH && !number(i._arg2))) return false;
                    uses_float = true;
                    out[i._arg0] = make_scalar(AK_FLOAT);
                    break;
                }
                case _OP_GETOUTER: {
                    const int index = i._arg1;
                    if(uid || !project_inputs || index < 0 || index >= p->_noutervalues) return false;
                    const auto &cell = closure->_outervalues[index];
                    if(sq_type(cell) != OT_OUTER || !_outer(cell)->_valptr) return false;
                    const auto &value = *_outer(cell)->_valptr;
                    const auto type = sq_type(value);
                    auto source = SQJitArenaInput::Capture;
                    if(type == OT_CLOSURE) {
                        if(SQJitArenaInput::predicate(_closure(value))) source = SQJitArenaInput::Predicate;
                        else if(!sqjit_optional_lookup_table(_closure(value))) return false;
                    } else if(type != OT_TABLE && type != OT_ARRAY && type != OT_STRING) return false;
                    auto slot = inputIndex(index);
                    if(slot < 0) {
                        if(inputs.size() >= SQJitArenaInput::Limit) return false;
                        const uint8_t depth = SQJitArenaInput::arrayDepth(value);
                        if(type == OT_ARRAY && !depth) {
                            if(!membership || !_array(value)->Size() ||
                               sq_type(_array(value)->_values[0]) != OT_TABLE) return false;
                            source = SQJitArenaInput::Rows;
                        }
                        slot = (int)inputs.size();
                        inputs.push_back({index, SQObjectPtr(), type, depth, source, {}});
                    }
                    if(inputs[slot].source == SQJitArenaInput::Rows) {
                        out[i._arg0] = make_scalar(AK_ROWS);
                        out[i._arg0].ref_id = slot;
                        break;
                    }
                    out[i._arg0] = make_scalar(source == SQJitArenaInput::Predicate ? AK_PREP_PREDICATE :
                                               type == OT_CLOSURE ? AK_PREP_LOOKUP :
                                               type == OT_TABLE ? AK_SET :
                                               type == OT_STRING ? AK_VIEW : AK_PARTS);
                    if(type == OT_ARRAY) out[i._arg0].mask = inputs[slot].depth - 1;
                    break;
                }
                case _OP_LOADINT:
                    out[i._arg0] = make_scalar(AK_INT);
                    break;
                case _OP_LOADBOOL:
                    out[i._arg0] = make_scalar(AK_BOOL);
                    break;
                case _OP_TYPEOF: {
                    const auto &value = u.state[ip][i._arg1];
                    if(value.kind == AK_UNSET) break;
                    // Only the non-delegable types proven during binding
                    // have a fixed name. Never suppress a _typeof method.
                    if(!UnitCode::extended || value.nullable ||
                       (value.kind != AK_PARTS && !is_text(value.kind))) return false;
                    out[i._arg0] = make_scalar(AK_VIEW);
                    break;
                }
                case _OP_CLONE: {
                    const auto &array = u.state[ip][i._arg1];
                    if(array.kind == AK_UNSET) break;
                    if(array.kind != AK_FIXED) return false;
                    out[i._arg0] = array;
                    break;
                }
                case _OP_CLOSURE: {
                    const auto &capture = u.state[ip][ArenaUnit::capture(up, i._arg1)];
                    if(capture.kind == AK_UNSET) break;
                    if(capture.kind != AK_ARR || capture.nullable) return false;
                    for(size_t s = 0; s < arr_elem_types.size(); ++s)
                        if((capture.mask & (1u << s)) && arr_elem_types[s].kind != AK_BOOL) return false;
                    out[i._arg0] = make_scalar(AK_PREP_SCAN);
                    out[i._arg0].ref_id = i._arg1;
                    break;
                }
                case _OP_LOADNULLS:
                    for(SQInteger n = 0; n < i._arg1; ++n) out[i._arg0 + n] = make_scalar(AK_NULL);
                    if(ip+1 < up->_ninstructions && up->_instructions[ip+1].op == _OP_FOREACH)
                        out[i._arg0+2] = make_scalar(AK_ITER);
                    break;
                case _OP_FOREACH: {
                    const auto &recv = u.state[ip][i._arg0];
                    out[i._arg2+2] = make_scalar(AK_ITER);
                    if(recv.kind == AK_UNSET) break;
                    if(recv.kind == AK_PARTS) {
                        if(recv.nullable) return false;
                        out[i._arg2] = make_scalar(AK_INT);
                        out[i._arg2+1] = element_type(recv);
                        break;
                    }
                    if(recv.kind != AK_ARR && recv.kind != AK_TBL) return false;
                    bool table = recv.kind == AK_TBL;
                    if(table && !table_key(recv, AK_STR_LIT)) return false;
                    out[i._arg2] = make_scalar(table ? AK_STR_LIT : AK_INT);
                    const auto &values = table ? tbl_val_types : arr_elem_types;
                    for(size_t site = 0; site < values.size(); ++site)
                        if(recv.mask & (1u << site)) merge_type(out[i._arg2+1], values[site]);
                    break;
                }
                case _OP_POSTFOREACH:
                    break;
                case _OP_LOAD:
                    out[i._arg0] = lit_type(i._arg1);
                    break;
                case _OP_DLOAD:
                    out[i._arg0] = lit_type(i._arg1);
                    out[i._arg2] = lit_type(i._arg3);
                    break;
                case _OP_MOVE:
                    out[i._arg0] = operand(i._arg1);
                    break;
                case _OP_DMOVE:
                    out[i._arg0] = operand(i._arg1);
                    out[i._arg2] = (i._arg3 == i._arg0) ? out[i._arg0] : operand(i._arg3);
                    break;
                case _OP_INCL:
                case _OP_PINCL: {
                    auto t = operand(i._arg1);
                    if(t.kind == AK_INT || t.kind == AK_UNSET) {
                        out[i._arg1] = t;
                        if(i.op == _OP_PINCL && i._arg0 != 255) out[i._arg0] = t;
                    } else hard_fail = true;
                    break;
                }
                case _OP_NEG: {
                    auto t = operand(i._arg1);
                    if(t.kind == AK_INT || t.kind == AK_FLOAT || t.kind == AK_UNSET) {
                        if(t.kind == AK_FLOAT) uses_float = true;
                        out[i._arg0] = t;
                    } else hard_fail = true;
                    break;
                }
                case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD: {
                    auto lt = u.state[ip][i._arg2], rt = u.state[ip][i._arg1];
                    if(lt.kind == AK_UNSET || rt.kind == AK_UNSET) { out[i._arg0] = AType(); break; }
                    if(UnitCode::extended && i.op == _OP_ADD && is_text(lt.kind) && is_text(rt.kind)) {
                        text_storage = true;
                        out[i._arg0] = make_scalar(AK_VIEW);
                    } else if((lt.kind == AK_MIXED || rt.kind == AK_MIXED) &&
                              (lt.kind == AK_MIXED || lt.kind == AK_INT || lt.kind == AK_FLOAT) &&
                              (rt.kind == AK_MIXED || rt.kind == AK_INT || rt.kind == AK_FLOAT) &&
                              (i.op == _OP_ADD || i.op == _OP_SUB || i.op == _OP_MUL)) {
                        uses_float = true;
                        out[i._arg0] = make_scalar(lt.kind == AK_FLOAT || rt.kind == AK_FLOAT ? AK_FLOAT : AK_MIXED);
                    } else if(lt.kind == AK_INT && rt.kind == AK_INT) {
                        out[i._arg0] = make_scalar(AK_INT);
                    } else if((lt.kind == AK_FLOAT || lt.kind == AK_INT) &&
                              (rt.kind == AK_FLOAT || rt.kind == AK_INT) && i.op != _OP_MOD) {
                        uses_float = true;
                        out[i._arg0] = make_scalar(AK_FLOAT);
                    } else hard_fail = true;
                    break;
                }
                case _OP_BITW: {
                    auto lt = u.state[ip][i._arg2], rt = u.state[ip][i._arg1];
                    if(lt.kind == AK_UNSET || rt.kind == AK_UNSET) { out[i._arg0] = AType(); break; }
                    if(lt.kind == AK_INT && rt.kind == AK_INT) out[i._arg0] = make_scalar(AK_INT);
                    else hard_fail = true;
                    break;
                }
                case _OP_BWNOT: {
                    auto t = operand(i._arg1);
                    if(t.kind == AK_INT || t.kind == AK_UNSET) out[i._arg0] = t;
                    else hard_fail = true;
                    break;
                }
                case _OP_NOT:
                    out[i._arg0] = make_scalar(AK_BOOL);
                    break;
                case _OP_EQ: case _OP_NE: {
                    auto lt = u.state[ip][i._arg2];
                    auto rt = i._arg3 ? lit_type(i._arg1) : u.state[ip][i._arg1];
                    if(lt.kind == AK_FLOAT || rt.kind == AK_FLOAT) uses_float = true;
                    out[i._arg0] = make_scalar(AK_BOOL);
                    break;
                }
                case _OP_CMP: {
                    auto lt = u.state[ip][i._arg2], rt = u.state[ip][i._arg1];
                    if(lt.kind == AK_FLOAT || rt.kind == AK_FLOAT) uses_float = true;
                    out[i._arg0] = make_scalar(AK_BOOL);
                    break;
                }
                case _OP_JCMP: {
                    auto lt = u.state[ip][i._arg2], rt = u.state[ip][i._arg0];
                    if(lt.kind == AK_FLOAT || rt.kind == AK_FLOAT) uses_float = true;
                    break;
                }
                case _OP_JZ: {
                    auto t = u.state[ip][i._arg0];
                    if(t.kind == AK_FLOAT) uses_float = true;
                    break;
                }
                case _OP_AND: case _OP_OR:
                    // Only the taken edge copies the selected value.
                    out[i._arg0] = u.state[ip][i._arg0];
                    break;
                case _OP_APPENDARRAY: {
                    auto recv = u.state[ip][i._arg0];
                    if(recv.kind == AK_FIXED) {
                        if(!u.offsets.count(ip)) return false;
                        auto kind = i._arg2 == AAT_INT ? AK_INT : operand(i._arg1).kind;
                        if(((recv.mask >> (4*u.offsets.at(ip))) & 15u) != kind) return false;
                        break;
                    }
                    if(!UnitCode::extended || recv.kind != AK_ARR || recv.nullable) { hard_fail = true; break; }
                    AType value;
                    switch(i._arg2) {
                    case AAT_STACK: value = operand(i._arg1); break;
                    case AAT_LITERAL: value = lit_type(i._arg1); break;
                    case AAT_BOOL: value = make_scalar(AK_BOOL); break;
                    case AAT_INT: value = make_scalar(AK_INT); break;
                    default: hard_fail = true; break;
                    }
                    for(size_t s = 0; s < arr_elem_types.size(); ++s)
                        if((recv.mask & (1u << s)) && merge_type(arr_elem_types[s], value)) changed = true;
                    break;
                }
                case _OP_NEWOBJ: {
                    if(i._arg3 == NOT_ARRAY) {
                        SQInteger sid = u.arr_site_at[ip];
                        auto literal = UnitCode::extended ? u.fixedLiteral(ip, copies) : AType();
                        if(literal.kind == AK_FIXED) {
                            out[i._arg0] = literal;
                            fixed_values = true;
                            u.offsets[ip] = literal.ref_id;
                        } else out[i._arg0] = make_arr(1u << sid, false);
                    } else if(i._arg3 == NOT_TABLE) {
                        SQInteger sid = u.tbl_site_at[ip];
                        out[i._arg0] = make_tbl(1u << sid, false);
                    } else hard_fail = true;
                    break;
                }
                case _OP_GETBASE:
                    if(!UnitCode::extended || u.owner_klass < 0 || !u.closure->_base) return false;
                    out[i._arg0] = make_scalar(AK_BASE);
                    out[i._arg0].ref_id = (int32_t)uid;
                    break;
                case _OP_GETK: {
                    auto recv = u.state[ip][i._arg2];
                    if(recv.kind == AK_UNSET || recv.kind == AK_NULL) { out[i._arg0] = AType(); break; }
                    if(i._arg1 < 0 || i._arg1 >= up->_nliterals) { hard_fail = true; break; }
                    const auto &key = up->_literals[i._arg1];
                    if(recv.kind == AK_ROW && sq_type(key) == OT_STRING) {
                        if(uid || (size_t)recv.ref_id >= inputs.size()) return false;
                        auto &input = inputs[recv.ref_id];
                        if(input.source != SQJitArenaInput::Rows) return false;
                        // The first element selects a layout. Entry guards check
                        // every element, including later rows and replacements.
                        const auto &outer = closure->_outervalues[input.parameter];
                        const auto *rows = sq_type(outer) == OT_OUTER ? _outer(outer)->_valptr : nullptr;
                        if(!rows || sq_type(*rows) != OT_ARRAY || !_array(*rows)->Size()) return false;
                        const auto &sample = _array(*rows)->_values[0];
                        if(sq_type(sample) != OT_TABLE) return false;
                        auto *v = _table(sample)->GetRawSlot(key);
                        if(!v || (sq_type(*v) != OT_STRING && sq_type(*v) != OT_TABLE)) return false;
                        if(input.column(key) < 0) {
                            if(input.columns.size() >= SQJitArenaInput::Limit) return false;
                            input.columns.push_back({key, sq_type(*v)});
                        }
                        out[i._arg0] = make_scalar(sq_type(*v) == OT_STRING ? AK_VIEW : AK_SET);
                    } else if(recv.kind == AK_SET && sq_type(key) == OT_STRING) {
                        // The preceding capture must define this exact receiver
                        // on every path. A table parameter may share its index.
                        if(uid || !ip || u.analysis.leaders[ip]) return false;
                        const auto &def = up->_instructions[ip-1];
                        if(def.op != _OP_GETOUTER || def._arg0 != i._arg2 ||
                           !input_type(def._arg1, key, out[i._arg0], true)) return false;
                    } else if(recv.kind == AK_INPUT && sq_type(key) == OT_STRING) {
                        if(uid || !input_type(i._arg2, key, out[i._arg0], false)) return false;
                    } else if(recv.kind == AK_BASE && sq_type(key) == OT_STRING) {
                        if(recv.ref_id != (int32_t)uid) return false;
                        auto id = bind_base_method(u, key);
                        if(id < 0) return false;
                        out[i._arg0] = make_scalar(AK_PREP_BASE);
                        out[i._arg0].ref_id = (int32_t)id;
                    } else if(recv.kind == AK_ROOT && sq_type(key) == OT_STRING) {
                        SQObjectPtr val;
                        if(!_table(stack[0])->GetRaw(key, val)) { hard_fail = true; break; }
                        if(sq_type(val) == OT_CLOSURE) {
                            SQInteger fid = get_or_bind_free(key, _closure(val));
                            if(fid < 0) { hard_fail = true; break; }
                            AType ft; ft.kind = AK_FUNC_REF; ft.ref_id = (int32_t)fid;
                            out[i._arg0] = ft;
                        } else { hard_fail = true; break; }
                    } else if(recv.kind == AK_OBJ && sq_type(key) == OT_STRING) {
                        SQString *ks = _string(key);
                        AType ft;
                        for(size_t k = 0; k < classes.size(); ++k) {
                            if(!(recv.mask & (1u << k))) continue;
                            auto it = classes[k].field_map.find(ks);
                            if(it == classes[k].field_map.end()) { hard_fail = true; break; }
                            merge_type(ft, classes[k].field_types[it->second]);
                        }
                        if(ft.kind == AK_FLOAT) uses_float = true;
                        out[i._arg0] = ft;
                    } else if(UnitCode::extended && is_text(recv.kind) && sq_type(key) == OT_INTEGER) {
                        out[i._arg0] = make_scalar(AK_INT);
                    } else if(recv.kind == AK_PARTS && sq_type(key) == OT_INTEGER) {
                        out[i._arg0] = element_type(recv);
                    } else if(recv.kind == AK_ARR && sq_type(key) == OT_INTEGER) {
                        AType et;
                        for(size_t s = 0; s < arr_elem_types.size(); ++s) {
                            if(recv.mask & (1u << s)) merge_type(et, arr_elem_types[s]);
                        }
                        out[i._arg0] = et;
                    } else if(UnitCode::extended && recv.kind == AK_TBL && sq_type(key) == OT_STRING &&
                              table_key(recv, AK_STR_LIT, _string(key))) {
                        out[i._arg0] = table_load(recv, _string(key));
                    } else hard_fail = true;
                    break;
                }
                case _OP_GET: {
                    auto recv = u.state[ip][i._arg1];
                    auto idx = u.state[ip][i._arg2];
                    if(recv.kind == AK_UNSET || recv.kind == AK_NULL || idx.kind == AK_UNSET) { out[i._arg0] = AType(); break; }
                    if(recv.kind == AK_INPUT && idx.kind == AK_STR_LIT && idx.str_lit) {
                        if(uid || !input_type(i._arg1, SQObjectPtr(idx.str_lit), out[i._arg0], false)) return false;
                    } else if(recv.kind == AK_OBJ && idx.kind == AK_STR_LIT && idx.str_lit) {
                        AType ft;
                        for(size_t k = 0; k < classes.size(); ++k) {
                            if(!(recv.mask & (1u << k))) continue;
                            auto it = classes[k].field_map.find(idx.str_lit);
                            if(it == classes[k].field_map.end()) { hard_fail = true; break; }
                            merge_type(ft, classes[k].field_types[it->second]);
                        }
                        if(ft.kind == AK_FLOAT) uses_float = true;
                        out[i._arg0] = ft;
                    } else if(recv.kind == AK_ROOT && idx.kind == AK_STR_LIT && idx.str_lit) {
                        SQObjectPtr key(idx.str_lit), val;
                        if(!_table(stack[0])->GetRaw(key, val)) { hard_fail = true; break; }
                        if(sq_type(val) == OT_CLOSURE) {
                            SQInteger fid = get_or_bind_free(key, _closure(val));
                            if(fid < 0) { hard_fail = true; break; }
                            AType ft; ft.kind = AK_FUNC_REF; ft.ref_id = (int32_t)fid;
                            out[i._arg0] = ft;
                        } else { hard_fail = true; break; }
                    } else if(UnitCode::extended && is_text(recv.kind) && idx.kind == AK_INT) {
                        out[i._arg0] = make_scalar(AK_INT);
                    } else if(recv.kind == AK_ROWS && idx.kind == AK_INT) {
                        out[i._arg0] = make_scalar(AK_ROW);
                        out[i._arg0].ref_id = recv.ref_id;
                    } else if(recv.kind == AK_PARTS && idx.kind == AK_INT) {
                        out[i._arg0] = element_type(recv);
                    } else if(recv.kind == AK_FIXED && idx.kind == AK_INT) {
                        int k = u.fixedIndex(ip, recv);
                        if(k < 0) return false;
                        u.offsets[ip] = k;
                        out[i._arg0] = make_scalar((AKind)((recv.mask >> (4*k)) & 15u));
                    } else if(recv.kind == AK_ARR && idx.kind == AK_INT) {
                        AType et;
                        for(size_t s = 0; s < arr_elem_types.size(); ++s) {
                            if(recv.mask & (1u << s)) merge_type(et, arr_elem_types[s]);
                        }
                        out[i._arg0] = et;
                    } else if(recv.kind == AK_TBL) {
                        if(!load_keys(recv, idx, out[i._arg0])) hard_fail = true;
                    } else hard_fail = true;
                    break;
                }
                case _OP_INC: case _OP_PINC:
                case _OP_COMPARITH: {
                    const bool inc = i.op != _OP_COMPARITH;
                    if(!UnitCode::extended || (!inc && i._arg3 != '+' && i._arg3 != '-' && i._arg3 != '*')) return false;
                    auto array = u.state[ip][inc ? i._arg1 : (uint32_t)i._arg1 >> 16];
                    auto key = u.state[ip][i._arg2];
                    // Integer updates require every alias to have integer elements.
                    // A float or handle at any possible site conflicts at convergence.
                    auto rhs = inc ? make_scalar(AK_INT) : operand(i._arg1 & 0xffff);
                    if(array.kind == AK_UNSET || key.kind == AK_UNSET || rhs.kind == AK_UNSET) break;
                    if(rhs.kind != AK_FLOAT && rhs.kind != AK_INT) return false;
                    if(extended_records && array.kind == AK_TBL &&
                       key.kind == AK_STR_LIT && records) {
                        // Prefix/postfix updates share the checked field address
                        // used by compound assignments. Only lower unit steps.
                        if(inc && (!key.str_lit || (i._arg3 != 1 && i._arg3 != 255))) return false;
                        AType lhs;
                        if(rhs.kind != AK_INT || !load_keys(array, key, lhs) || !records) return false;
                        if(lhs.kind != AK_UNSET && lhs.kind != AK_INT) return false;
                        out[i._arg0] = rhs;
                        break;
                    }
                    if(array.kind == AK_OBJ && key.kind == AK_STR_LIT && key.str_lit) {
                        if(inc && i._arg3 != 1 && i._arg3 != 255) return false;
                        // Every receiver must keep its numeric representation.
                        // A later conflicting store also rejects the whole plan.
                        for(size_t k = 0; k < classes.size(); ++k) {
                            if(!(array.mask & (1u << k))) continue;
                            const auto &ci = classes[k];
                            auto it = ci.field_map.find(key.str_lit);
                            if(it == ci.field_map.end() || ci.field_types[it->second].kind != rhs.kind ||
                               optional_number(ci.field_types[it->second])) return false;
                        }
                        out[i._arg0] = rhs;
                        break;
                    }
                    if(array.kind == AK_FIXED && key.kind == AK_INT && rhs.kind == AK_INT) {
                        int k = u.fixedIndex(ip, array);
                        if(k < 0 || ((array.mask >> (4*k)) & 15u) != AK_INT) return false;
                        u.offsets[ip] = k;
                        out[i._arg0] = rhs;
                        break;
                    }
                    if(array.kind != AK_ARR || key.kind != AK_INT) return false;
                    for(size_t s = 0; s < arr_elem_types.size(); ++s)
                        if((array.mask & (1u << s)) && merge_type(arr_elem_types[s], rhs)) changed = true;
                    out[i._arg0] = rhs;
                    break;
                }
                case _OP_SET: {
                    auto recv = u.state[ip][i._arg1];
                    auto key = u.state[ip][i._arg2];
                    auto val = operand(i._arg3);
                    if(i._arg0 != 255) out[i._arg0] = val;
                    if(recv.kind == AK_UNSET || recv.kind == AK_NULL || key.kind == AK_UNSET || val.kind == AK_UNSET) break;
                    if(recv.kind == AK_OBJ && key.kind == AK_STR_LIT && key.str_lit) {
                        for(size_t k = 0; k < classes.size(); ++k) {
                            if(!(recv.mask & (1u << k))) continue;
                            auto it = classes[k].field_map.find(key.str_lit);
                            if(it == classes[k].field_map.end()) { hard_fail = true; break; }
                            if(merge_member(classes[k].field_types[it->second], val)) changed = true;
                        }
                    } else if(recv.kind == AK_ARR && key.kind == AK_INT) {
                        for(size_t s = 0; s < arr_elem_types.size(); ++s) {
                            if(recv.mask & (1u << s)) {
                                if(merge_type(arr_elem_types[s], val)) changed = true;
                            }
                        }
                    } else if(recv.kind == AK_TBL) {
                        if(!table_store(recv, key, val)) hard_fail = true;
                    } else hard_fail = true;
                    break;
                }
                case _OP_NEWSLOT: {
                    auto recv = u.state[ip][i._arg1];
                    auto key = u.state[ip][i._arg2];
                    auto val = operand(i._arg3);
                    if(i._arg0 != 255) out[i._arg0] = val;
                    if(recv.kind == AK_UNSET || recv.kind == AK_NULL || key.kind == AK_UNSET || val.kind == AK_UNSET) break;
                    if(recv.kind == AK_TBL) {
                        if(!table_store(recv, key, val)) hard_fail = true;
                    } else hard_fail = true;
                    break;
                }
                case _OP_EXISTS: {
                    auto recv = u.state[ip][i._arg1];
                    auto key = u.state[ip][i._arg2];
                    if(recv.kind == AK_SET) {
                        if(key.kind != AK_UNSET && (!is_text(key.kind) || key.nullable)) return false;
                        out[i._arg0] = make_scalar(AK_BOOL);
                        break;
                    }
                    if(recv.kind != AK_UNSET && recv.kind != AK_NULL && recv.kind != AK_TBL) { hard_fail = true; break; }
                    if(recv.kind == AK_TBL && key.kind != AK_UNSET && !eachKey(key, [&](SQString *name) {
                        return table_key(recv, key.kind == AK_VIEW ? AK_STR_LIT : key.kind, name);
                    })) return false;
                    out[i._arg0] = make_scalar(AK_BOOL);
                    break;
                }
                case _OP_DELETE: {
                    auto recv = u.state[ip][i._arg1];
                    auto key = u.state[ip][i._arg2];
                    if(recv.kind == AK_UNSET || recv.kind == AK_NULL || key.kind == AK_UNSET) { out[i._arg0] = AType(); break; }
                    if(key.kind == AK_VIEW) computed_keys = true;
                    if(recv.kind == AK_TBL && table_key(recv, key.kind == AK_VIEW ? AK_STR_LIT : key.kind)) {
                        AType vt;
                        for(size_t s = 0; s < tbl_val_types.size(); ++s) {
                            if(recv.mask & (1u << s)) merge_type(vt, tbl_val_types[s]);
                        }
                        out[i._arg0] = vt;
                    } else hard_fail = true;
                    break;
                }
                case _OP_PREPCALL:
                case _OP_PREPCALLK: {
                    SQObjectPtr key;
                    SQString *ks = nullptr;
                    if(i.op == _OP_PREPCALLK) {
                        if(i._arg1 < 0 || i._arg1 >= up->_nliterals || sq_type(up->_literals[i._arg1]) != OT_STRING) {
                            hard_fail = true; break;
                        }
                        key = up->_literals[i._arg1];
                        ks = _string(key);
                    } else {
                        auto kt = u.state[ip][i._arg1];
                        if(kt.kind == AK_UNSET) { out[i._arg0] = AType(); out[i._arg3] = AType(); break; }
                        if(kt.kind != AK_STR_LIT || !kt.str_lit) { hard_fail = true; break; }
                        ks = kt.str_lit;
                        key = SQObjectPtr(ks);
                    }
                    auto recv = u.state[ip][i._arg2];
                    if(recv.kind == AK_UNSET || recv.kind == AK_NULL) { out[i._arg0] = AType(); out[i._arg3] = AType(); break; }
                    auto prepare_root = [&](bool fallback) -> bool {
                        // A fallback supplies the instance as this. Only a free
                        // function that ignores it can use our root receiver model.
                        SQObjectPtr val;
                        if(!_table(stack[0])->GetRaw(key, val)) return false;
                        if(UnitCode::extended && sq_type(val) == OT_NATIVECLOSURE && !_nativeclosure(val)->_env &&
                           sq_nativeclosure_is_base_array(_nativeclosure(val))) {
                            if(sq_type(array_constructor) != OT_NULL && _rawval(array_constructor) != _rawval(key)) {
                                return false;
                            }
                            array_constructor = key;
                            out[i._arg0] = make_scalar(AK_PREP_ARRAY_CTOR);
                            out[i._arg3] = recv;
                        } else if(UnitCode::extended && sq_type(val) == OT_NATIVECLOSURE && !_nativeclosure(val)->_env &&
                                  _nativeclosure(val)->_function == sq_std_string_split_fn()) {
                            if(sq_type(split_key) != OT_NULL && _rawval(split_key) != _rawval(key)) return false;
                            split_key = key;
                            out[i._arg0] = make_scalar(AK_PREP_TEXT);
                            out[i._arg0].ref_id = TEXT_SPLIT;
                            out[i._arg3] = recv;
                        } else if(UnitCode::extended && sq_type(val) == OT_NATIVECLOSURE && !_nativeclosure(val)->_env) {
                            const auto *spec = sqjit_math_spec(_nativeclosure(val));
                            if(!spec || (!spec->unary && !spec->binary)) return false;
                            add_num_binding(key, spec->kind);
                            out[i._arg0] = make_scalar(AK_PREP_MATH);
                            out[i._arg0].ref_id = spec->kind;
                            out[i._arg3] = recv;
                            uses_float = true;
                        } else if(sq_type(val) == OT_CLASS) {
                            SQInteger kid = get_or_bind_class(_class(val), key);
                            if(kid < 0) return false;
                            AType pt; pt.kind = AK_PREP_CTOR; pt.ref_id = (int32_t)kid;
                            out[i._arg0] = pt; out[i._arg3] = make_scalar(AK_ROOT);
                        } else if(sq_type(val) == OT_CLOSURE) {
                            SQInteger fid = get_or_bind_free(key, _closure(val));
                            if(fid < 0 || (fallback && units[fid].analysis.live_in[0].test(0))) return false;
                            AType pt; pt.kind = AK_PREP_FREE; pt.ref_id = (int32_t)fid;
                            out[i._arg0] = pt; out[i._arg3] = make_scalar(AK_ROOT);
                        } else return false;
                        return true;
                    };
                    if(recv.kind == AK_ROOT) {
                        if(!prepare_root(false)) hard_fail = true;
                    } else if(recv.kind == AK_OBJ) {
                        bool all_have_method = true;
                        for(size_t k = 0; k < classes.size(); ++k) {
                            if(!(recv.mask & (1u << k))) continue;
                            auto *slot = classes[k].cls->_members->GetRawSlot(key);
                            if(!slot || !_ismethod(*slot)) { all_have_method = false; break; }
                        }
                        if(all_have_method) {
                            for(size_t k = 0; k < classes.size(); ++k) {
                                if(!(recv.mask & (1u << k))) continue;
                                if(get_or_bind_method((SQInteger)k, ks) < 0) { hard_fail = true; break; }
                            }
                            if(hard_fail) break;
                            AType pt; pt.kind = AK_PREP_METHOD; pt.mask = recv.mask; pt.str_lit = ks;
                            out[i._arg0] = pt; out[i._arg3] = recv;
                            // x64 guards the receiver at preparation, before
                            // evaluating the arguments. Only success reaches CALL.
                            if(UnitCode::extended) out[i._arg3].nullable = false;
                        } else if(i._arg2 == 0 && u.owner_klass >= 0) {
                            if(!record_root_fallback(u.owner_klass, u.closure, key) || !prepare_root(true)) hard_fail = true;
                        } else { hard_fail = true; break; }
                    } else if(UnitCode::extended && recv.kind == AK_TBL && !recv.nullable &&
                              ks->_len == 3 && !memcmp(ks->_val, _SC("len"), 3*sizeof(SQChar))) {
                        if(!table_key(recv, AK_STR_LIT)) return false;
                        table_length = true;
                        out[i._arg0] = make_scalar(AK_PREP_TABLE_LEN);
                        out[i._arg3] = recv;
                    } else if(UnitCode::extended && (is_text(recv.kind) || recv.kind == AK_PARTS)) {
                        auto named = [&](const SQChar *name) {
                            return ks->_len == (SQInteger)scstrlen(name) &&
                                !memcmp(ks->_val, name, ks->_len * sizeof(SQChar));
                        };
                        if(named(_SC("len"))) {
                            if(recv.kind == AK_PARTS) arr_del_flags |= 2;
                            else string_length = true;
                            out[i._arg0] = make_scalar(AK_PREP_STRING_LEN);
                            out[i._arg0].ref_id = recv.kind == AK_PARTS;
                        } else {
                            AType pt = make_scalar(AK_PREP_TEXT);
                            if(recv.kind == AK_PARTS) {
                                if(!named(_SC("join"))) return false;
                                pt.ref_id = TEXT_JOIN;
                            } else if(named(_SC("find"))) pt.ref_id = TEXT_FIND;
                            else if(named(_SC("split"))) pt.ref_id = TEXT_STRING_SPLIT;
                            else if(named(_SC("slice"))) pt.ref_id = TEXT_SLICE;
                            else if(named(_SC("tolower"))) pt.ref_id = TEXT_LOWER;
                            else if(named(_SC("toupper"))) pt.ref_id = TEXT_UPPER;
                            else return false;
                            out[i._arg0] = pt;
                        }
                        out[i._arg3] = recv;
                    } else if(UnitCode::extended && recv.kind == AK_INT &&
                              ks->_len == 8 && !memcmp(ks->_val, _SC("tostring"), 8*sizeof(SQChar))) {
                        out[i._arg0] = make_scalar(AK_PREP_TEXT);
                        out[i._arg0].ref_id = TEXT_INTEGER;
                        out[i._arg3] = recv;
                    } else if(recv.kind == AK_ARR) {
                        AType pt; pt.kind = AK_PREP_ARR;
                        if(ks->_len == 6 && !memcmp(ks->_val, _SC("append"), 6)) { pt.ref_id = 0; arr_del_flags |= 1; }
                        else if(ks->_len == 3 && !memcmp(ks->_val, _SC("len"), 3)) { pt.ref_id = 1; arr_del_flags |= 2; }
                        else if(UnitCode::extended && ks->_len == 5 && !memcmp(ks->_val, _SC("clear"), 5)) { pt.ref_id = 4; arr_del_flags |= 16; }
                        else if(UnitCode::extended && ks->_len == 3 && !memcmp(ks->_val, _SC("pop"), 3)) { pt.ref_id = 3; arr_del_flags |= 8; }
                        else if(UnitCode::extended && ks->_len == 4 && !memcmp(ks->_val, _SC("join"), 4)) {
                            pt.kind = AK_PREP_TEXT;
                            pt.ref_id = TEXT_ARRAY_JOIN;
                        }
                        else if(ks->_len == 4 && !memcmp(ks->_val, _SC("sort"), 4)) { pt.ref_id = 2; arr_del_flags |= 4; }
                        else { hard_fail = true; break; }
                        out[i._arg0] = pt; out[i._arg3] = recv;
                    } else if(recv.kind == AK_INT || recv.kind == AK_FLOAT) {
                        AType pt; pt.kind = AK_PREP_NUM;
                        if(ks->_len == 7 && !memcmp(ks->_val, _SC("tofloat"), 7)) {
                            pt.ref_id = 0; uses_float = true; add_num_binding(key, 0);
                        } else if(ks->_len == 9 && !memcmp(ks->_val, _SC("tointeger"), 9)) {
                            pt.ref_id = 1; add_num_binding(key, SQ_JIT_TO_INTEGER);
                        } else { hard_fail = true; break; }
                        out[i._arg0] = pt; out[i._arg3] = recv;
                    } else hard_fail = true;
                    break;
                }
                case _OP_CALL:
                case _OP_TAILCALL: {
                    auto fn_t = u.state[ip][i._arg1];
                    if(fn_t.kind == AK_UNSET) {
                        if(i.op == _OP_CALL && i._arg0 != 255) out[i._arg0] = AType();
                        break;
                    }
                    AType res_t;
                    if(fn_t.kind == AK_PREP_MATH) {
                        const auto *spec = sq_native_math_spec((SQNativeMathKind)fn_t.ref_id);
                        if(!spec || i._arg3 != spec->nargs+1) return false;
                        for(SQInteger n = 1; n < i._arg3; ++n) {
                            auto kind = u.state[ip][i._arg2+n].kind;
                            if(kind != AK_UNSET && kind != AK_INT && kind != AK_FLOAT) return false;
                        }
                        res_t = make_scalar(AK_FLOAT);
                    } else if(fn_t.kind == AK_PREP_SCAN || fn_t.kind == AK_PREP_PREDICATE ||
                              fn_t.kind == AK_PREP_LOOKUP) {
                        if(i._arg3 != 2 || i.op != _OP_CALL) return false;
                        const auto &arg = u.state[ip][i._arg2+1];
                        if(arg.kind == AK_UNSET) break;
                        if(!is_text(arg.kind) || arg.nullable) return false;
                        if(fn_t.kind == AK_PREP_LOOKUP) {
                            lookup_calls = true;
                            res_t = make_scalar(AK_INT);
                            res_t.nullable = true;
                        } else res_t = make_scalar(AK_BOOL);
                    } else if(fn_t.kind == AK_PREP_TABLE_LEN) {
                        auto self = u.state[ip][i._arg2];
                        if(i._arg3 != 1 || self.kind != AK_TBL || self.nullable) return false;
                        res_t = make_scalar(AK_INT);
                    } else if(fn_t.kind == AK_PREP_STRING_LEN) {
                        auto self = u.state[ip][i._arg2].kind;
                        if(i._arg3 != 1 || (fn_t.ref_id ? self != AK_PARTS : !is_text(self))) return false;
                        res_t = make_scalar(AK_INT);
                    } else if(fn_t.kind == AK_PREP_TEXT) {
                        const auto argc = i._arg3;
                        auto arg = [&](int n) { return n < argc ? u.state[ip][i._arg2+n].kind : AK_UNSET; };
                        res_t = make_scalar(AK_VIEW);
                        switch(fn_t.ref_id) {
                        case TEXT_FIND:
                            if((argc != 2 && argc != 3) || !is_text(arg(0)) || !is_text(arg(1)) ||
                               (argc == 3 && arg(2) != AK_INT)) return false;
                            res_t = make_scalar(AK_INT);
                            res_t.nullable = true;
                            break;
                        case TEXT_SLICE: case TEXT_LOWER: case TEXT_UPPER:
                            if(!is_text(arg(0)) || argc > 3 || (argc > 1 && arg(1) != AK_INT) ||
                               (argc > 2 && arg(2) != AK_INT)) return false;
                            break;
                        case TEXT_INTEGER:
                            if(arg(0) != AK_INT || argc != 1) return false;
                            break;
                        case TEXT_STRING_SPLIT:
                            if((argc != 2 && argc != 3) || !is_text(arg(0)) || !is_text(arg(1)) ||
                               (argc == 3 && arg(2) != AK_INT)) return false;
                            res_t = make_scalar(AK_PARTS);
                            break;
                        case TEXT_SPLIT:
                            if((argc != 3 && argc != 4) || !is_text(arg(1)) || !is_text(arg(2)) ||
                               (argc == 4 && arg(3) != AK_BOOL)) return false;
                            res_t = make_scalar(AK_PARTS);
                            break;
                        case TEXT_ARRAY_JOIN: {
                            auto self = u.state[ip][i._arg2];
                            if(self.kind != AK_ARR || argc > 2 || (argc == 2 && !is_text(arg(1)))) return false;
                            // An unpopulated allocation site is an empty
                            // array. Recheck every alias on each type pass.
                            for(size_t site = 0; site < arr_elem_types.size(); ++site) {
                                if(!(self.mask & (1u << site))) continue;
                                const auto &elem = arr_elem_types[site];
                                if(elem.kind != AK_UNSET && (!is_text(elem.kind) || elem.nullable)) return false;
                            }
                            break;
                        }
                        case TEXT_JOIN:
                            if(arg(0) != AK_PARTS || u.state[ip][i._arg2].mask ||
                               argc > 2 || (argc == 2 && !is_text(arg(1)))) return false;
                            break;
                        default: return false;
                        }
                        text_methods |= 1u << fn_t.ref_id;
                        if(fn_t.ref_id != TEXT_FIND) text_storage = true;
                    } else if(fn_t.kind == AK_PREP_ARRAY_CTOR) {
                        if(i._arg3 != 3) return false;
                        auto count = u.state[ip][i._arg2+1].kind;
                        auto fill = u.state[ip][i._arg2+2].kind;
                        if(count == AK_UNSET || fill == AK_UNSET) break;
                        if(count != AK_INT || ((fill < AK_NULL || fill > AK_TBL) && fill != AK_STR_LIT)) return false;
                        auto &site = u.arr_site_at[ip];
                        if(site < 0) {
                            if(arr_elem_types.size() >= 32) { hard_fail = true; break; }
                            site = (SQInteger)arr_elem_types.size();
                            arr_elem_types.push_back(AType());
                        }
                        if(merge_type(arr_elem_types[site], operand(i._arg2+2))) changed = true;
                        res_t = make_arr(1u << site);
                    } else if(fn_t.kind == AK_PREP_CTOR) {
                        SQInteger kid = fn_t.ref_id;
                        SQInteger cuid = classes[kid].ctor_unit;
                        if(cuid >= 0) {
                            if(units[cuid].proto->_nparameters != i._arg3) { hard_fail = true; break; }
                            for(SQInteger a = 1; a < i._arg3; ++a) {
                                if(merge_type(units[cuid].param_types[a], operand(i._arg2 + a))) changed = true;
                            }
                        } else if(i._arg3 != 1) { hard_fail = true; break; }
                        res_t = make_obj(1u << kid, false);
                    } else if(fn_t.kind == AK_PREP_METHOD) {
                        for(size_t k = 0; k < classes.size(); ++k) {
                            if(!(fn_t.mask & (1u << k))) continue;
                            auto it = classes[k].method_unit.find(fn_t.str_lit);
                            if(it == classes[k].method_unit.end()) { hard_fail = true; break; }
                            SQInteger muid = it->second;
                            if(units[muid].proto->_nparameters != i._arg3) { hard_fail = true; break; }
                            for(SQInteger a = 1; a < i._arg3; ++a) {
                                if(merge_member(units[muid].param_types[a], operand(i._arg2 + a))) changed = true;
                            }
                            merge_type(res_t, units[muid].ret_type);
                        }
                    } else if(fn_t.kind == AK_PREP_FREE || fn_t.kind == AK_PREP_BASE) {
                        SQInteger fuid = fn_t.ref_id;
                        if(fn_t.kind == AK_PREP_BASE && u.state[ip][i._arg2] != units[fuid].param_types[0]) return false;
                        if(units[fuid].proto->_nparameters != i._arg3) { hard_fail = true; break; }
                        for(SQInteger a = 1; a < i._arg3; ++a) {
                            if(merge_type(units[fuid].param_types[a], operand(i._arg2 + a))) changed = true;
                        }
                        res_t = units[fuid].ret_type;
                    } else if(fn_t.kind == AK_PREP_ARR) {
                        auto arr_t = u.state[ip][i._arg2];
                        if(fn_t.ref_id == 0) { // append(val)
                            if(i._arg3 != 2 || arr_t.kind != AK_ARR) { hard_fail = true; break; }
                            auto vt = operand(i._arg2 + 1);
                            for(size_t s = 0; s < arr_elem_types.size(); ++s) {
                                if(arr_t.mask & (1u << s)) {
                                    if(merge_type(arr_elem_types[s], vt)) changed = true;
                                }
                            }
                            res_t = arr_t;
                        } else if(fn_t.ref_id == 1) { // len()
                            if(i._arg3 != 1 || arr_t.kind != AK_ARR) { hard_fail = true; break; }
                            res_t = make_scalar(AK_INT);
                        } else if(UnitCode::extended && fn_t.ref_id == 4) { // clear()
                            if(i._arg3 != 1 || arr_t.kind != AK_ARR) return false;
                            res_t = arr_t;
                        } else if(UnitCode::extended && fn_t.ref_id == 3) { // pop()
                            if(i._arg3 != 1 || arr_t.kind != AK_ARR) return false;
                            for(size_t site = 0; site < arr_elem_types.size(); ++site)
                                if(arr_t.mask & (1u << site)) merge_type(res_t, arr_elem_types[site]);
                        } else if(fn_t.ref_id == 2) { // sort(cmp)
                            if(i._arg3 != 2 || arr_t.kind != AK_ARR) { hard_fail = true; break; }
                            auto cmp_t = u.state[ip][i._arg2 + 1];
                            if(cmp_t.kind == AK_UNSET) { res_t = arr_t; break; }
                            if(cmp_t.kind != AK_FUNC_REF) { hard_fail = true; break; }
                            SQInteger fuid = cmp_t.ref_id;
                            if(units[fuid].proto->_nparameters != 3) { hard_fail = true; break; }
                            AType et;
                            for(size_t s = 0; s < arr_elem_types.size(); ++s) {
                                if(arr_t.mask & (1u << s)) merge_type(et, arr_elem_types[s]);
                            }
                            if(merge_type(units[fuid].param_types[1], et)) changed = true;
                            if(merge_type(units[fuid].param_types[2], et)) changed = true;
                            res_t = arr_t;
                        } else { hard_fail = true; break; }
                    } else if(fn_t.kind == AK_PREP_NUM) {
                        auto receiver = u.state[ip][i._arg2].kind;
                        if(i._arg3 != 1 || (receiver != AK_INT && receiver != AK_FLOAT)) { hard_fail = true; break; }
                        if(receiver == AK_FLOAT) uses_float = true;
                        res_t = make_scalar(fn_t.ref_id == 0 ? AK_FLOAT : AK_INT);
                    } else { hard_fail = true; break; }

                    if(i.op == _OP_TAILCALL) {
                        if(res_t.kind != AK_UNSET && merge_type(u.ret_type, res_t)) changed = true;
                    } else if(i._arg0 != 255) {
                        out[i._arg0] = (res_t.kind == AK_VOID) ? make_scalar(AK_NULL) : res_t;
                    }
                    break;
                }
                case _OP_RETURN: {
                    if(i._arg0 == 255) {
                        if(merge_type(u.ret_type, make_scalar(AK_VOID))) changed = true;
                    } else {
                        auto rt = operand(i._arg1);
                        if(rt.kind != AK_UNSET && merge_type(u.ret_type, rt)) changed = true;
                    }
                    break;
                }
                default:
                    hard_fail = true;
                    break;
                }
                if(hard_fail) break;

                auto prop = [&](SQInteger dest) {
                    if(dest < 0 || dest >= up->_ninstructions) return;
                    if(u.state[dest].empty()) {
                        u.state[dest] = out;
                        changed = true;
                        return;
                    }
                    for(SQInteger r = 0; r < up->_stacksize; ++r) {
                        if(merge_type(u.state[dest][r], out[r])) changed = true;
                        const auto &merged = u.state[dest][r];
                        if((((allow_mixed || allow_members) && merged.kind == AK_MIXED && out[r].kind != AK_MIXED) ||
                            (optional_number(merged) && !optional_number(out[r]))) && u.analysis.live_in[dest].test(r))
                            u.promotions[ip].emplace_back(r, out[r].kind);
                    }
                };
                // Native delegates fall through a VM tail call to RETURN.
                // Both arena emitters return the result directly, so require
                // that exact continuation and follow only explicit jumps to it.
                if(i.op == _OP_TAILCALL) {
                    if(ip + 1 >= up->_ninstructions || i._arg0 == 255) return false;
                    const auto &ret = up->_instructions[ip+1];
                    if(ret.op != _OP_RETURN || ret._arg0 == 255 || ret._arg1 != i._arg0) return false;
                } else if(f.fallthrough) prop(ip + 1);
                if(i.op == _OP_AND || i.op == _OP_OR) out[i._arg0] = operand(i._arg2);
                if(f.target >= 0) prop(f.target);
            }
        }
    }
    // Length reads on captured or caller-owned arrays need no private container
    // or text storage. Both emitters guard the inputs and the len delegate.
    const bool projected_length = (string_length || (saw_foreach && (arr_del_flags & 2))) && !inputs.empty();
    bool row_inputs = false;
    for(const auto &input : inputs) if(input.source == SQJitArenaInput::Rows) {
        if(input.columns.empty()) return false;
        row_inputs = true;
    }
    if(hard_fail || changed || (!scalar && classes.empty() && !row_inputs && !projected_length && sq_type(record_body) == OT_NULL &&
                               !text_methods && !text_storage && !lookup_calls &&
                               (!saw_container || (arr_elem_types.empty() && tbl_val_types.empty())))) {
        if(retry_transient) attempt.MarkTransient();
        return false;
    }

    // Validate converged types: root must return scalar; no conflicts; all sort comparators return AK_INT.
    root_ret = units[0].ret_type.kind;
    if(root_ret != AK_INT && root_ret != AK_FLOAT && root_ret != AK_BOOL) return false;
    if(units[0].ret_type.nullable) return false;
    if(root_ret == AK_FLOAT) uses_float = true;
    // The page allocator must not rewind while a row can be referenced.
    if(fixed_values && text_storage) return false;

    for(const auto &ci : classes) {
        if((SQInteger)ci.binding.fields.size() > max_fields) max_fields = (SQInteger)ci.binding.fields.size();
        for(const auto &ft : ci.field_types) {
            if(ft.kind == AK_CONFLICT) return false;
            if(ft.kind == AK_FLOAT) uses_float = true;
            if(optional_number(ft)) optional_fields = true;
        }
    }
    // Private member tags share the optional field storage. Keep them
    // separate from nullable numbers and from mixed-index containers.
    if(mixed_members && (optional_fields || !tbl_val_types.empty())) return false;
    for(const auto &et : arr_elem_types) {
        if(et.kind == AK_CONFLICT || optional_number(et)) return false;
        if(et.kind == AK_MIXED) mixed_values = true;
        if(et.kind == AK_FLOAT) uses_float = true;
    }
    // A temporary slice may be reclaimed before its containing record.
    if(!records || (stores_views && text_storage)) record_fields.clear();
    if(!record_fields.empty()) max_fields = std::max(max_fields, (SQInteger)record_fields.size());
    for(const auto &vt : tbl_val_types) {
        if((vt.kind == AK_CONFLICT && record_fields.empty()) || optional_number(vt)) return false;
        if(vt.kind == AK_FLOAT) uses_float = true;
    }
    for(size_t uid = 0; uid < units.size(); ++uid) {
        const auto &u = units[uid];
        if(u.ret_type.kind == AK_CONFLICT || u.ret_type.kind == AK_UNSET) return false;
        // No hidden dependencies on the previous occupant of a VM stack slot.
        for(SQInteger r = u.proto->_nparameters; r < u.proto->_stacksize; ++r)
            if(u.analysis.live_in[0].test(r)) return false;
        if(u.kind == U_ROOT && u.ret_type.kind == AK_VOID) return false;
        for(const auto &pt : u.param_types) if(pt.kind == AK_CONFLICT || optional_number(pt)) return false;
        if(optional_number(u.ret_type) || (mixed_members && u.ret_type.kind == AK_MIXED)) return false;
        if(mixed_members && !u.promotions.empty()) return false;
        if(allow_optional) for(const auto &edge : u.promotions) {
            const auto &f = u.analysis.facts[edge.first];
            for(const auto &def : edge.second)
                if((def.second != AK_NULL && def.second != AK_FLOAT) ||
                   (f.target >= 0 && f.writes.test(def.first))) return false;
        }
        for(SQInteger ip = 0; ip < u.proto->_ninstructions; ++ip) {
            if(u.state[ip].empty()) continue;
            const auto &i = u.proto->_instructions[ip];
            for(SQInteger r = 0; r < u.proto->_stacksize; ++r) {
                if(u.analysis.facts[ip].reads.test(r)) {
                    auto rk = u.state[ip][r].kind;
                    if(rk == AK_CONFLICT || rk == AK_UNSET) return false;
                    // No escaping, rebinding, or passing this handle as a value.
                    if((rk == AK_PREP_SCAN || rk == AK_PREP_PREDICATE || rk == AK_PREP_LOOKUP) &&
                       (i.op != _OP_CALL || r != i._arg1 || (r >= i._arg2 && r < i._arg2 + i._arg3)))
                        return false;
                    if(optional_number(u.state[ip][r])) {
                        // Optional payloads stay in locals and instance fields.
                        // A callee or container must never see an untagged null.
                        if(!optional_fields) return false;
                        switch(i.op) {
                        case _OP_SET:
                            if(i._arg3 != r || u.state[ip][i._arg1].kind != AK_OBJ) return false;
                            break;
                        case _OP_EQ: case _OP_NE:
                            if(u.state[ip][i._arg2].kind != AK_NULL &&
                               !(i._arg3 ? sq_type(u.proto->_literals[i._arg1]) == OT_NULL :
                                          u.state[ip][i._arg1].kind == AK_NULL)) return false;
                            break;
                        case _OP_MOVE: case _OP_DMOVE:
                        case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: break;
                        default: return false;
                        }
                    }
                    if(rk == AK_MIXED && mixed_members) {
                        // A callee only accepts statically typed arguments.
                        // A field value cannot escape into a container or an
                        // untagged call, or reach an unsupported opcode.
                        switch(i.op) {
                        case _OP_SET:
                            if(i._arg3 != r || u.state[ip][i._arg1].kind != AK_OBJ) return false;
                            break;
                        case _OP_MOVE: case _OP_DMOVE:
                        case _OP_ADD: case _OP_SUB: case _OP_MUL: break;
                        default: return false;
                        }
                    } else if(rk == AK_MIXED) {
                        mixed_values = true;
                        switch(i.op) {
                        case _OP_MOVE: case _OP_DMOVE: case _OP_SET:
                        case _OP_EQ: case _OP_NE:
                        case _OP_ADD: case _OP_SUB: case _OP_MUL: break;
                        default: return false;
                        }
                    }
                    // Missing views must never reach delegates. Comparing
                    // two projected array addresses would lose VM aliasing.
                    if((rk == AK_VIEW || rk == AK_PARTS) && u.state[ip][r].nullable) {
                        if(i.op == _OP_EQ || i.op == _OP_NE) {
                            if(i._arg3) {
                                const auto literal = sq_type(u.proto->_literals[i._arg1]);
                                if(literal != OT_NULL && !(rk == AK_VIEW && literal == OT_STRING)) return false;
                            } else {
                                auto lhs = u.state[ip][i._arg2].kind, rhs = u.state[ip][i._arg1].kind;
                                if(!view_null_test(lhs, rhs) && !(is_text(lhs) && is_text(rhs))) return false;
                            }
                        } else if(rk == AK_VIEW) {
                            if(i.op != _OP_MOVE && i.op != _OP_DMOVE) return false;
                        } else if(!(i.op == _OP_GET && r == i._arg1) &&
                                  !(i.op == _OP_GETK && r == i._arg2)) return false;
                    }
                    // Projected rows are immutable and have no observable identity.
                    if(rk == AK_ROWS && (i.op != _OP_GET || r != i._arg1)) return false;
                    if(rk == AK_ROW && (i.op != _OP_GETK || r != i._arg2)) return false;
                    if(rk == AK_SET && !(i.op == _OP_GETK && r == i._arg2) && (i.op != _OP_EXISTS || r != i._arg1 ||
                       u.state[ip][r].nullable || !is_text(u.state[ip][i._arg2].kind))) return false;
                    if((rk == AK_ITER) != (i.op == _OP_FOREACH && r == i._arg2 + 2)) return false;
                }
            }
            if(i.op == _OP_COMPARITH || i.op == _OP_INC || i.op == _OP_PINC) {
                auto kind = u.state[ip][i.op == _OP_COMPARITH ? (uint32_t)i._arg1 >> 16 : i._arg1].kind;
                if(kind != AK_ARR && kind != AK_FIXED && !(UnitCode::extended && kind == AK_OBJ) &&
                   !(kind == AK_TBL && !record_fields.empty())) return false;
            }
            if((i.op == _OP_GETK || i.op == _OP_PREPCALL || i.op == _OP_PREPCALLK) && u.state[ip][i._arg2].kind == AK_NULL)
                return false;
            if((i.op == _OP_GET || i.op == _OP_SET || i.op == _OP_NEWSLOT || i.op == _OP_EXISTS || i.op == _OP_DELETE) &&
               u.state[ip][i._arg1].kind == AK_NULL)
                return false;
            if((i.op == _OP_CALL || i.op == _OP_TAILCALL) && u.state[ip][i._arg1].kind == AK_PREP_ARR &&
               u.state[ip][i._arg1].ref_id == 2) {
                SQInteger fuid = u.state[ip][i._arg2 + 1].ref_id;
                if(fuid < 0 || units[fuid].ret_type.kind != AK_INT) return false;
            }
        }
    }

    if(mixed_values) {
        if(!allow_mixed || units.size() != 1 || !classes.empty() || !tbl_val_types.empty() ||
           text_storage || text_methods || arr_del_flags) return false;
        auto &u = units.front();
        for(const auto &edge : u.promotions) {
            const auto &f = u.analysis.facts[edge.first];
            for(const auto &def : edge.second) {
                if(def.second == AK_UNSET || (f.target >= 0 && f.writes.test(def.first))) return false;
            }
        }
        for(SQInteger ip=0; ip<p->_ninstructions; ++ip) {
            if(u.state[ip].empty()) continue;
            const auto &i = p->_instructions[ip];
            if(i.op == _OP_CALL && u.state[ip][i._arg1].kind != AK_PREP_ARRAY_CTOR) return false;
            if(i.op == _OP_GET || i.op == _OP_GETK || i.op == _OP_SET) {
                const auto &a = u.state[ip][i.op == _OP_GETK ? i._arg2 : i._arg1];
                if(a.kind != AK_ARR || a.nullable || !a.mask || (a.mask & (a.mask-1))) return false;
            }
        }
    }
    return true;
}
