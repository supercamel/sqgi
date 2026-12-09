// LLVM local arena-backed object/class/array/table compiler pass.
// Included by sqjit_backend_llvm.cpp inside the anonymous namespace.

struct SQJitArenaArr {
    SQInteger *data;
    SQInteger len;
    SQInteger cap;
    SQInteger inline_data[16];
};

struct SQJitArenaIntTbl {
    SQInteger *keys;
    SQInteger *vals;
    uint8_t *states; // 0 = empty, 1 = occupied, 2 = tombstone
    SQInteger cap;
    SQInteger count;
    SQInteger used;
    SQInteger inline_keys[32];
    SQInteger inline_vals[32];
    uint8_t inline_states[32];
};

struct SQJitObjArena {
    SQInteger *obj_mem;      // flat array of [obj_cap * obj_stride]; index 0 unused (null)
    SQInteger obj_len;       // next free object index (starts at 1)
    SQInteger obj_cap;       // capacity in objects
    SQInteger obj_stride;    // 1 + max_fields
    SQJitArenaArr *arrs;     // index 0 unused (null)
    SQInteger arr_len;       // starts at 1
    SQInteger arr_cap;       // starts at 32
    SQJitArenaIntTbl *tbls;  // index 0 unused (null)
    SQInteger tbl_len;       // starts at 1
    SQInteger tbl_cap;       // starts at 8
    SQInteger obj_inline[1024];
    SQJitArenaArr arr_inline[32];
    SQJitArenaIntTbl tbl_inline[8];
};

static void arena_init(SQJitObjArena *a, SQInteger stride) {
    a->obj_mem = a->obj_inline;
    a->obj_len = 1;
    a->obj_stride = stride;
    a->obj_cap = 1024 / stride;
    a->arrs = a->arr_inline;
    a->arr_len = 1;
    a->arr_cap = 32;
    a->tbls = a->tbl_inline;
    a->tbl_len = 1;
    a->tbl_cap = 8;
}

static void arena_destroy(SQJitObjArena *a) {
    if(a->obj_mem && a->obj_mem != a->obj_inline) std::free(a->obj_mem);
    for(SQInteger i = 1; i < a->arr_len; ++i) {
        if(a->arrs[i].data && a->arrs[i].data != a->arrs[i].inline_data)
            std::free(a->arrs[i].data);
    }
    if(a->arrs && a->arrs != a->arr_inline) std::free(a->arrs);
    for(SQInteger i = 1; i < a->tbl_len; ++i) {
        if(a->tbls[i].keys && a->tbls[i].keys != a->tbls[i].inline_keys) {
            std::free(a->tbls[i].keys);
            std::free(a->tbls[i].vals);
            std::free(a->tbls[i].states);
        }
    }
    if(a->tbls && a->tbls != a->tbl_inline) std::free(a->tbls);
}

static SQInteger arena_grow_obj(SQJitObjArena *a) {
    if(a->obj_cap >= (1 << 20)) return 0;
    SQInteger new_cap = a->obj_cap > 0 ? a->obj_cap * 2 : 256;
    if(new_cap > (1 << 20)) new_cap = (1 << 20);
    size_t bytes = (size_t)new_cap * (size_t)a->obj_stride * sizeof(SQInteger);
    SQInteger *mem = nullptr;
    if(a->obj_mem == a->obj_inline) {
        mem = (SQInteger *)std::malloc(bytes);
        if(!mem) return 0;
        std::memcpy(mem, a->obj_inline, (size_t)a->obj_len * (size_t)a->obj_stride * sizeof(SQInteger));
    } else {
        mem = (SQInteger *)std::realloc(a->obj_mem, bytes);
        if(!mem) return 0;
    }
    a->obj_mem = mem;
    a->obj_cap = new_cap;
    return 1;
}

static SQInteger arena_alloc_arr(SQJitObjArena *a) {
    if(a->arr_len >= a->arr_cap) {
        if(a->arr_cap >= (1 << 18)) return 0;
        SQInteger new_cap = a->arr_cap * 2;
        SQJitArenaArr *old_arrs = a->arrs;
        SQJitArenaArr *narr = (SQJitArenaArr *)std::malloc((size_t)new_cap * sizeof(SQJitArenaArr));
        if(!narr) return 0;
        std::memcpy(narr, old_arrs, (size_t)a->arr_len * sizeof(SQJitArenaArr));
        for(SQInteger i = 1; i < a->arr_len; ++i) {
            if(old_arrs[i].data == old_arrs[i].inline_data) {
                narr[i].data = narr[i].inline_data;
            }
        }
        if(old_arrs != a->arr_inline) std::free(old_arrs);
        a->arrs = narr;
        a->arr_cap = new_cap;
    }
    SQInteger idx = a->arr_len++;
    SQJitArenaArr *arr = &a->arrs[idx];
    arr->data = arr->inline_data;
    arr->len = 0;
    arr->cap = 16;
    return idx;
}

static SQInteger arena_arr_append(SQJitObjArena *a, SQInteger arr_idx, SQInteger val) {
    if(arr_idx <= 0 || arr_idx >= a->arr_len) return 0;
    SQJitArenaArr *arr = &a->arrs[arr_idx];
    if(arr->len >= arr->cap) {
        if(arr->cap >= (1 << 20)) return 0;
        SQInteger new_cap = arr->cap * 2;
        SQInteger *ndata = nullptr;
        if(arr->data == arr->inline_data) {
            ndata = (SQInteger *)std::malloc((size_t)new_cap * sizeof(SQInteger));
            if(!ndata) return 0;
            std::memcpy(ndata, arr->inline_data, (size_t)arr->len * sizeof(SQInteger));
        } else {
            ndata = (SQInteger *)std::realloc(arr->data, (size_t)new_cap * sizeof(SQInteger));
            if(!ndata) return 0;
        }
        arr->data = ndata;
        arr->cap = new_cap;
    }
    arr->data[arr->len++] = val;
    return 1;
}

static SQInteger arena_alloc_tbl(SQJitObjArena *a) {
    if(a->tbl_len >= a->tbl_cap) {
        if(a->tbl_cap >= (1 << 16)) return 0;
        SQInteger new_cap = a->tbl_cap * 2;
        SQJitArenaIntTbl *old_tbls = a->tbls;
        SQJitArenaIntTbl *ntbl = (SQJitArenaIntTbl *)std::malloc((size_t)new_cap * sizeof(SQJitArenaIntTbl));
        if(!ntbl) return 0;
        std::memcpy(ntbl, old_tbls, (size_t)a->tbl_len * sizeof(SQJitArenaIntTbl));
        for(SQInteger i = 1; i < a->tbl_len; ++i) {
            if(old_tbls[i].keys == old_tbls[i].inline_keys) {
                ntbl[i].keys = ntbl[i].inline_keys;
                ntbl[i].vals = ntbl[i].inline_vals;
                ntbl[i].states = ntbl[i].inline_states;
            }
        }
        if(old_tbls != a->tbl_inline) std::free(old_tbls);
        a->tbls = ntbl;
        a->tbl_cap = new_cap;
    }
    SQInteger idx = a->tbl_len++;
    SQJitArenaIntTbl *t = &a->tbls[idx];
    t->keys = t->inline_keys;
    t->vals = t->inline_vals;
    t->states = t->inline_states;
    t->cap = 32;
    t->count = 0;
    t->used = 0;
    std::memset(t->inline_states, 0, sizeof(t->inline_states));
    return idx;
}

static inline size_t arena_hash_int(SQInteger key) {
    uint64_t x = (uint64_t)key * 11400714819323198485ULL;
    return (size_t)(x ^ (x >> 32));
}

static SQInteger arena_tbl_rehash(SQJitArenaIntTbl *t) {
    SQInteger new_cap = (t->count * 4 >= t->cap) ? t->cap * 2 : t->cap;
    if(new_cap > (1 << 20)) return 0;
    bool use_inline = (new_cap == 32);
    SQInteger tmp_keys[32], tmp_vals[32];
    uint8_t tmp_states[32];
    SQInteger *nk = nullptr, *nv = nullptr;
    uint8_t *ns = nullptr;
    if(use_inline) {
        std::memcpy(tmp_keys, t->keys, 32 * sizeof(SQInteger));
        std::memcpy(tmp_vals, t->vals, 32 * sizeof(SQInteger));
        std::memcpy(tmp_states, t->states, 32);
        nk = t->inline_keys;
        nv = t->inline_vals;
        ns = t->inline_states;
        std::memset(ns, 0, 32);
        size_t mask = 31;
        for(SQInteger i = 0; i < 32; ++i) {
            if(tmp_states[i] != 1) continue;
            size_t slot = arena_hash_int(tmp_keys[i]) & mask;
            while(ns[slot] == 1) slot = (slot + 1) & mask;
            nk[slot] = tmp_keys[i];
            nv[slot] = tmp_vals[i];
            ns[slot] = 1;
        }
        t->used = t->count;
        return 1;
    }
    nk = (SQInteger *)std::malloc((size_t)new_cap * sizeof(SQInteger));
    nv = (SQInteger *)std::malloc((size_t)new_cap * sizeof(SQInteger));
    ns = (uint8_t *)std::calloc((size_t)new_cap, 1);
    if(!nk || !nv || !ns) {
        std::free(nk); std::free(nv); std::free(ns);
        return 0;
    }
    size_t mask = (size_t)new_cap - 1;
    for(SQInteger i = 0; i < t->cap; ++i) {
        if(t->states[i] != 1) continue;
        size_t slot = arena_hash_int(t->keys[i]) & mask;
        while(ns[slot] == 1) slot = (slot + 1) & mask;
        nk[slot] = t->keys[i];
        nv[slot] = t->vals[i];
        ns[slot] = 1;
    }
    if(t->keys != t->inline_keys) {
        std::free(t->keys);
        std::free(t->vals);
        std::free(t->states);
    }
    t->keys = nk;
    t->vals = nv;
    t->states = ns;
    t->cap = new_cap;
    t->used = t->count;
    return 1;
}

static SQInteger arena_tbl_exists(SQJitObjArena *a, SQInteger tbl_idx, SQInteger key) {
    if(tbl_idx <= 0 || tbl_idx >= a->tbl_len) return 0;
    SQJitArenaIntTbl *t = &a->tbls[tbl_idx];
    size_t mask = (size_t)t->cap - 1;
    size_t slot = arena_hash_int(key) & mask;
    for(;;) {
        uint8_t st = t->states[slot];
        if(st == 0) return 0;
        if(st == 1 && t->keys[slot] == key) return 1;
        slot = (slot + 1) & mask;
    }
}

static SQInteger arena_tbl_get(SQJitObjArena *a, SQInteger tbl_idx, SQInteger key, SQInteger *out_val) {
    if(tbl_idx <= 0 || tbl_idx >= a->tbl_len) return 0;
    SQJitArenaIntTbl *t = &a->tbls[tbl_idx];
    size_t mask = (size_t)t->cap - 1;
    size_t slot = arena_hash_int(key) & mask;
    for(;;) {
        uint8_t st = t->states[slot];
        if(st == 0) return 0;
        if(st == 1 && t->keys[slot] == key) { *out_val = t->vals[slot]; return 1; }
        slot = (slot + 1) & mask;
    }
}

static SQInteger arena_tbl_newslot(SQJitObjArena *a, SQInteger tbl_idx, SQInteger key, SQInteger val) {
    if(tbl_idx <= 0 || tbl_idx >= a->tbl_len) return 0;
    SQJitArenaIntTbl *t = &a->tbls[tbl_idx];
    if(t->used * 4 >= t->cap * 3) {
        if(!arena_tbl_rehash(t)) return 0;
    }
    size_t mask = (size_t)t->cap - 1;
    size_t slot = arena_hash_int(key) & mask;
    SQInteger first_tomb = -1;
    for(;;) {
        uint8_t st = t->states[slot];
        if(st == 0) {
            size_t dst = first_tomb >= 0 ? (size_t)first_tomb : slot;
            if(first_tomb < 0) t->used++;
            t->keys[dst] = key;
            t->vals[dst] = val;
            t->states[dst] = 1;
            t->count++;
            return 1;
        }
        if(st == 1 && t->keys[slot] == key) {
            t->vals[slot] = val;
            return 1;
        }
        if(st == 2 && first_tomb < 0) first_tomb = (SQInteger)slot;
        slot = (slot + 1) & mask;
    }
}

static SQInteger arena_tbl_set(SQJitObjArena *a, SQInteger tbl_idx, SQInteger key, SQInteger val) {
    if(tbl_idx <= 0 || tbl_idx >= a->tbl_len) return 0;
    SQJitArenaIntTbl *t = &a->tbls[tbl_idx];
    size_t mask = (size_t)t->cap - 1;
    size_t slot = arena_hash_int(key) & mask;
    for(;;) {
        uint8_t st = t->states[slot];
        if(st == 0) return 0;
        if(st == 1 && t->keys[slot] == key) { t->vals[slot] = val; return 1; }
        slot = (slot + 1) & mask;
    }
}

static SQInteger arena_tbl_del(SQJitObjArena *a, SQInteger tbl_idx, SQInteger key, SQInteger *out_val) {
    if(tbl_idx <= 0 || tbl_idx >= a->tbl_len) return 0;
    SQJitArenaIntTbl *t = &a->tbls[tbl_idx];
    size_t mask = (size_t)t->cap - 1;
    size_t slot = arena_hash_int(key) & mask;
    for(;;) {
        uint8_t st = t->states[slot];
        if(st == 0) return 0;
        if(st == 1 && t->keys[slot] == key) {
            if(out_val) *out_val = t->vals[slot];
            t->states[slot] = 2;
            t->count--;
            return 1;
        }
        slot = (slot + 1) & mask;
    }
}

static SQInteger arena_delegates_match(SQSharedState *ss, SQInteger flags) {
    auto check_arr_del = [&](const SQChar *name, bool (*pred)(SQNativeClosure *)) -> bool {
        if(sq_type(ss->_array_default_delegate) != OT_TABLE) return false;
        SQObjectPtr val;
        if(!_table(ss->_array_default_delegate)->GetStr(name, (SQInteger)scstrlen(name), val)) return false;
        return sq_type(val) == OT_NATIVECLOSURE && !_nativeclosure(val)->_env && pred(_nativeclosure(val));
    };
    if((flags & 1) && (!check_arr_del(_SC("append"), sq_nativeclosure_is_array_append) ||
                       sq_type(ss->_array_append_closure) != OT_NATIVECLOSURE ||
                       !sq_nativeclosure_is_array_append(_nativeclosure(ss->_array_append_closure)))) return 0;
    if((flags & 2) && (!check_arr_del(_SC("len"), sq_nativeclosure_is_default_len) ||
                       sq_type(ss->_array_len_closure) != OT_NATIVECLOSURE ||
                       !sq_nativeclosure_is_default_len(_nativeclosure(ss->_array_len_closure)))) return 0;
    if((flags & 4) && !check_arr_del(_SC("sort"), sq_nativeclosure_is_array_sort)) return 0;
    return 1;
}

static bool arena_snapshot_class(SQClass *c, const SQObjectPtr &key, SQJitClassBinding &b) {
    if(!c || !c->_locked || c->_udsize || c->_hook || c->_typetag || c->_defaultvalues.size() > 16) return false;
    for(SQInteger n = 0; n < MT_LAST; ++n) {
        if(sq_type(c->_metamethods[n]) != OT_NULL) return false;
    }
    b.key = key;
    b.target = SQObjectPtr(c->GetWeakRef(OT_CLASS));
    b.base = c->_base ? SQObjectPtr(c->_base->GetWeakRef(OT_CLASS)) : SQObjectPtr();
    b.constructor = c->_constructoridx;
    b.fields.resize(c->_defaultvalues.size());
    for(SQUnsignedInteger n = 0; n < c->_defaultvalues.size(); ++n) {
        const auto &v = c->_defaultvalues[n].val;
        auto t = sq_type(v);
        if(t != OT_NULL && t != OT_INTEGER && t != OT_FLOAT && t != OT_BOOL) return false;
        b.defaults.push_back(v);
    }
    SQObjectPtr iter, member, index;
    SQInteger next;
    while((next = c->_members->Next(false, iter, member, index)) != -1) {
        iter = next;
        if(!_isfield(index)) continue;
        if(sq_type(member) != OT_STRING || _member_idx(index) >= (SQInteger)b.fields.size()) return false;
        b.fields[_member_idx(index)] = member;
    }
    for(auto &field : b.fields) if(sq_type(field) != OT_STRING) return false;
    for(SQUnsignedInteger n = 0; n < c->_methods.size(); ++n) {
        const auto &v = c->_methods[n].val;
        if(sq_type(v) != OT_CLOSURE && sq_type(v) != OT_NATIVECLOSURE) return false;
        b.methods.push_back(SQObjectPtr(_refcounted(v)->GetWeakRef(sq_type(v))));
    }
    b.metamethods.resize(MT_LAST);
    return true;
}

static bool compile_arena_objects(SQFunctionProto *p, SQObjectPtr *stack, SQClosure *closure,
                                  SQJitNative *native, SQJitCompileAttempt &attempt) {
    if(!p || !stack || !native || !closure || closure->_env || sq_type(stack[0]) != OT_TABLE) return false;
    if(p->_bgenerator || p->_varparams || p->_ndefaultparams || p->_noutervalues) return false;
    if(p->_ninstructions <= 0 || p->_ninstructions > 512 || p->_stacksize <= 0 || p->_stacksize > 128) return false;
    if(p->_nparameters < 1 || p->_nparameters > 8) return false;

    // Quick pre-check: must reference at least one locked SQClass in root table.
    bool saw_class_ref = false;
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        const auto &i = p->_instructions[ip];
        if((i.op == _OP_PREPCALLK || i.op == _OP_GETK) && i._arg2 == 0 &&
           i._arg1 >= 0 && i._arg1 < p->_nliterals && sq_type(p->_literals[i._arg1]) == OT_STRING) {
            SQObjectPtr val;
            if(_table(stack[0])->GetRaw(p->_literals[i._arg1], val) && sq_type(val) == OT_CLASS) {
                saw_class_ref = true;
                break;
            }
        }
    }
    if(!saw_class_ref) return false;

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
        AK_STR_LIT,    // string literal (str_lit != nullptr)
        AK_FUNC_REF,   // ref_id = free_func_id
        AK_PREP_CTOR,  // ref_id = klass_id
        AK_PREP_METHOD,// mask = recv klass_mask, str_lit = method name
        AK_PREP_ARR,   // ref_id: 0=append, 1=len, 2=sort
        AK_PREP_NUM,   // ref_id: 0=tofloat, 1=tointeger
        AK_PREP_FREE,  // ref_id = free_func_id
        AK_CONFLICT
    };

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

    auto make_scalar = [](AKind k) -> AType { AType t; t.kind = k; return t; };
    auto make_obj = [](uint32_t m, bool nul = false) -> AType { AType t; t.kind = AK_OBJ; t.mask = m; t.nullable = nul; return t; };
    auto make_arr = [](uint32_t m, bool nul = false) -> AType { AType t; t.kind = AK_ARR; t.mask = m; t.nullable = nul; return t; };
    auto make_tbl = [](uint32_t m, bool nul = false) -> AType { AType t; t.kind = AK_TBL; t.mask = m; t.nullable = nul; return t; };

    auto merge_type = [&](AType &dst, const AType &src) -> bool {
        if(src.kind == AK_UNSET) return false;
        if(dst.kind == AK_UNSET) { dst = src; return true; }
        if(dst == src) return false;
        if(dst.kind == AK_CONFLICT) return false;
        if(src.kind == AK_CONFLICT) { dst.kind = AK_CONFLICT; return true; }
        if(dst.kind == AK_NULL && (src.kind == AK_OBJ || src.kind == AK_ARR || src.kind == AK_TBL)) {
            dst = src; dst.nullable = true; return true;
        }
        if(src.kind == AK_NULL && (dst.kind == AK_OBJ || dst.kind == AK_ARR || dst.kind == AK_TBL)) {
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

    // Validate entry arguments are scalar.
    std::vector<AType> root_args(p->_nparameters);
    root_args[0] = make_scalar(AK_ROOT);
    for(SQInteger i = 1; i < p->_nparameters; ++i) {
        auto t = sq_type(stack[i]);
        if(t == OT_INTEGER) root_args[i] = make_scalar(AK_INT);
        else if(t == OT_FLOAT) root_args[i] = make_scalar(AK_FLOAT);
        else if(t == OT_BOOL) root_args[i] = make_scalar(AK_BOOL);
        else return false;
    }

    struct ClassInfo {
        SQClass *cls = nullptr;
        SQJitClassBinding binding;
        std::vector<AType> field_types;
        std::map<SQString *, SQInteger> field_map;
        std::map<SQString *, SQInteger> method_unit; // method name -> unit_id
        SQInteger ctor_unit = -1;
    };

    enum UnitKind { U_ROOT, U_CTOR, U_METHOD, U_FREE };
    struct ArenaUnit {
        UnitKind kind = U_ROOT;
        SQFunctionProto *proto = nullptr;
        SQClosure *closure = nullptr;
        SQInteger owner_klass = -1;
        SQString *method_name = nullptr;
        std::vector<AType> param_types;
        AType ret_type;
        SQBytecodeAnalysis analysis;
        std::vector<std::vector<AType>> state;
        std::vector<SQInteger> arr_site_at; // per-ip arr site id or -1
        std::vector<SQInteger> tbl_site_at; // per-ip tbl site id or -1
        LLVMValueRef fn = nullptr;
        LLVMTypeRef fn_type = nullptr;
    };

    std::vector<ClassInfo> classes;
    std::vector<ArenaUnit> units;
    classes.reserve(16);
    units.reserve(48);
    std::map<SQClosure *, SQInteger> free_func_map; // closure -> unit_id
    std::vector<SQJitScalarBinding> func_bindings;
    std::vector<SQJitNumericBinding> num_bindings;
    std::vector<AType> arr_elem_types;
    std::vector<AType> tbl_val_types;
    arr_elem_types.reserve(32);
    tbl_val_types.reserve(16);
    SQInteger arr_del_flags = 0; // 1=append, 2=len, 4=sort
    bool uses_float = false;
    bool retry_transient = false;

    auto add_num_binding = [&](const SQObjectPtr &key) {
        for(const auto &nb : num_bindings) {
            if(nb.kind == 0 && sq_type(nb.key) == sq_type(key) && _rawval(nb.key) == _rawval(key)) return;
        }
        SQJitNumericBinding nb; nb.kind = 0; nb.key = key;
        num_bindings.push_back(nb);
    };

    auto init_unit = [&](UnitKind kind, SQFunctionProto *up, SQClosure *uclo, SQInteger owner_k, SQString *mname) -> SQInteger {
        if(!up || up->_bgenerator || up->_varparams || up->_ndefaultparams || up->_noutervalues) return -1;
        if(up->_ninstructions <= 0 || up->_ninstructions > 512 || up->_stacksize <= 0 || up->_stacksize > 128) return -1;
        if(units.size() >= 48) return -1;
        ArenaUnit u;
        u.kind = kind;
        u.proto = up;
        u.closure = uclo;
        u.owner_klass = owner_k;
        u.method_name = mname;
        u.param_types.resize(up->_nparameters);
        if(!u.analysis.Build(up->_instructions, up->_ninstructions, up->_stacksize)) return -1;
        u.state.resize(up->_ninstructions);
        u.arr_site_at.assign(up->_ninstructions, -1);
        u.tbl_site_at.assign(up->_ninstructions, -1);
        for(SQInteger ip = 0; ip < up->_ninstructions; ++ip) {
            const auto &i = up->_instructions[ip];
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
            if(classes[k].cls == c) return (SQInteger)k;
        }
        if(classes.size() >= 16) return -1;
        ClassInfo ci;
        ci.cls = c;
        if(!arena_snapshot_class(c, key, ci.binding)) return -1;
        ci.field_types.resize(ci.binding.fields.size());
        for(size_t f = 0; f < ci.binding.fields.size(); ++f) {
            ci.field_map[_string(ci.binding.fields[f])] = (SQInteger)f;
            auto dt = sq_type(ci.binding.defaults[f]);
            if(dt == OT_INTEGER) ci.field_types[f] = make_scalar(AK_INT);
            else if(dt == OT_FLOAT) { ci.field_types[f] = make_scalar(AK_FLOAT); uses_float = true; }
            else if(dt == OT_BOOL) ci.field_types[f] = make_scalar(AK_BOOL);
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

    auto get_or_bind_free = [&](const SQObjectPtr &key, SQClosure *fc) -> SQInteger {
        if(!fc || fc->_env) return -1;
        auto it = free_func_map.find(fc);
        if(it != free_func_map.end()) return it->second;
        SQInteger uid = init_unit(U_FREE, fc->_function, fc, -1, nullptr);
        if(uid < 0) return -1;
        units[uid].param_types[0] = make_scalar(AK_ROOT);
        free_func_map[fc] = uid;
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

    // Global fixed-point type inference across all reachable units.
    bool changed = true;
    bool hard_fail = false;
    for(unsigned iter = 0; changed && !hard_fail && iter < 64; ++iter) {
        changed = false;
        for(size_t uid = 0; uid < units.size() && !hard_fail; ++uid) {
            auto &u = units[uid];
            SQFunctionProto *up = u.proto;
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
                case _OP_LINE:
                case _OP_JMP:
                    break;
                case _OP_LOADINT:
                    out[i._arg0] = make_scalar(AK_INT);
                    break;
                case _OP_LOADBOOL:
                    out[i._arg0] = make_scalar(AK_BOOL);
                    break;
                case _OP_LOADNULLS:
                    for(SQInteger n = 0; n < i._arg1; ++n) out[i._arg0 + n] = make_scalar(AK_NULL);
                    break;
                case _OP_LOAD:
                    out[i._arg0] = lit_type(i._arg1);
                    break;
                case _OP_DLOAD:
                    out[i._arg0] = lit_type(i._arg1);
                    out[i._arg2] = lit_type(i._arg3);
                    break;
                case _OP_MOVE:
                    out[i._arg0] = u.state[ip][i._arg1];
                    break;
                case _OP_DMOVE:
                    out[i._arg0] = u.state[ip][i._arg1];
                    out[i._arg2] = (i._arg3 == i._arg0) ? out[i._arg0] : u.state[ip][i._arg3];
                    break;
                case _OP_INCL:
                case _OP_PINCL: {
                    auto t = u.state[ip][i._arg1];
                    if(t.kind == AK_INT || t.kind == AK_UNSET) {
                        out[i._arg1] = t;
                        if(i._arg0 != 255) out[i._arg0] = t;
                    } else hard_fail = true;
                    break;
                }
                case _OP_NEG: {
                    auto t = u.state[ip][i._arg1];
                    if(t.kind == AK_INT || t.kind == AK_FLOAT || t.kind == AK_UNSET) {
                        if(t.kind == AK_FLOAT) uses_float = true;
                        out[i._arg0] = t;
                    } else hard_fail = true;
                    break;
                }
                case _OP_ADD: case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD: {
                    auto lt = u.state[ip][i._arg2], rt = u.state[ip][i._arg1];
                    if(lt.kind == AK_UNSET || rt.kind == AK_UNSET) { out[i._arg0] = AType(); break; }
                    if(lt.kind == AK_INT && rt.kind == AK_INT) {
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
                    auto t = u.state[ip][i._arg1];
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
                    out[i._arg0] = u.state[ip][i._arg2];
                    break;
                case _OP_NEWOBJ: {
                    if(i._arg3 == NOT_ARRAY) {
                        SQInteger sid = u.arr_site_at[ip];
                        out[i._arg0] = make_arr(1u << sid, false);
                    } else if(i._arg3 == NOT_TABLE) {
                        SQInteger sid = u.tbl_site_at[ip];
                        out[i._arg0] = make_tbl(1u << sid, false);
                    } else hard_fail = true;
                    break;
                }
                case _OP_GETK: {
                    auto recv = u.state[ip][i._arg2];
                    if(recv.kind == AK_UNSET || recv.kind == AK_NULL) { out[i._arg0] = AType(); break; }
                    if(i._arg1 < 0 || i._arg1 >= up->_nliterals) { hard_fail = true; break; }
                    const auto &key = up->_literals[i._arg1];
                    if(recv.kind == AK_ROOT && sq_type(key) == OT_STRING) {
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
                    } else if(recv.kind == AK_ARR && sq_type(key) == OT_INTEGER) {
                        AType et;
                        for(size_t s = 0; s < arr_elem_types.size(); ++s) {
                            if(recv.mask & (1u << s)) merge_type(et, arr_elem_types[s]);
                        }
                        out[i._arg0] = et;
                    } else hard_fail = true;
                    break;
                }
                case _OP_GET: {
                    auto recv = u.state[ip][i._arg1];
                    auto idx = u.state[ip][i._arg2];
                    if(recv.kind == AK_UNSET || recv.kind == AK_NULL || idx.kind == AK_UNSET) { out[i._arg0] = AType(); break; }
                    if(recv.kind == AK_OBJ && idx.kind == AK_STR_LIT && idx.str_lit) {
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
                    } else if(recv.kind == AK_ARR && idx.kind == AK_INT) {
                        AType et;
                        for(size_t s = 0; s < arr_elem_types.size(); ++s) {
                            if(recv.mask & (1u << s)) merge_type(et, arr_elem_types[s]);
                        }
                        out[i._arg0] = et;
                    } else if(recv.kind == AK_TBL && idx.kind == AK_INT) {
                        AType vt;
                        for(size_t s = 0; s < tbl_val_types.size(); ++s) {
                            if(recv.mask & (1u << s)) merge_type(vt, tbl_val_types[s]);
                        }
                        out[i._arg0] = vt;
                    } else hard_fail = true;
                    break;
                }
                case _OP_SET: {
                    auto recv = u.state[ip][i._arg1];
                    auto key = u.state[ip][i._arg2];
                    auto val = u.state[ip][i._arg3];
                    if(i._arg0 != 255) out[i._arg0] = val;
                    if(recv.kind == AK_UNSET || recv.kind == AK_NULL || key.kind == AK_UNSET || val.kind == AK_UNSET) break;
                    if(recv.kind == AK_OBJ && key.kind == AK_STR_LIT && key.str_lit) {
                        for(size_t k = 0; k < classes.size(); ++k) {
                            if(!(recv.mask & (1u << k))) continue;
                            auto it = classes[k].field_map.find(key.str_lit);
                            if(it == classes[k].field_map.end()) { hard_fail = true; break; }
                            if(merge_type(classes[k].field_types[it->second], val)) changed = true;
                        }
                    } else if(recv.kind == AK_ARR && key.kind == AK_INT) {
                        for(size_t s = 0; s < arr_elem_types.size(); ++s) {
                            if(recv.mask & (1u << s)) {
                                if(merge_type(arr_elem_types[s], val)) changed = true;
                            }
                        }
                    } else if(recv.kind == AK_TBL && key.kind == AK_INT) {
                        for(size_t s = 0; s < tbl_val_types.size(); ++s) {
                            if(recv.mask & (1u << s)) {
                                if(merge_type(tbl_val_types[s], val)) changed = true;
                            }
                        }
                    } else hard_fail = true;
                    break;
                }
                case _OP_NEWSLOT: {
                    auto recv = u.state[ip][i._arg1];
                    auto key = u.state[ip][i._arg2];
                    auto val = u.state[ip][i._arg3];
                    if(i._arg0 != 255) out[i._arg0] = val;
                    if(recv.kind == AK_UNSET || recv.kind == AK_NULL || key.kind == AK_UNSET || val.kind == AK_UNSET) break;
                    if(recv.kind == AK_TBL && key.kind == AK_INT) {
                        for(size_t s = 0; s < tbl_val_types.size(); ++s) {
                            if(recv.mask & (1u << s)) {
                                if(merge_type(tbl_val_types[s], val)) changed = true;
                            }
                        }
                    } else hard_fail = true;
                    break;
                }
                case _OP_EXISTS: {
                    auto recv = u.state[ip][i._arg1];
                    auto key = u.state[ip][i._arg2];
                    if(recv.kind != AK_UNSET && recv.kind != AK_NULL && recv.kind != AK_TBL) { hard_fail = true; break; }
                    if(key.kind != AK_UNSET && key.kind != AK_INT) { hard_fail = true; break; }
                    out[i._arg0] = make_scalar(AK_BOOL);
                    break;
                }
                case _OP_DELETE: {
                    auto recv = u.state[ip][i._arg1];
                    auto key = u.state[ip][i._arg2];
                    if(recv.kind == AK_UNSET || recv.kind == AK_NULL || key.kind == AK_UNSET) { out[i._arg0] = AType(); break; }
                    if(recv.kind == AK_TBL && key.kind == AK_INT) {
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
                    if(recv.kind == AK_ROOT) {
                        SQObjectPtr val;
                        if(!_table(stack[0])->GetRaw(key, val)) { hard_fail = true; break; }
                        if(sq_type(val) == OT_CLASS) {
                            SQInteger kid = get_or_bind_class(_class(val), key);
                            if(kid < 0) { hard_fail = true; break; }
                            AType pt; pt.kind = AK_PREP_CTOR; pt.ref_id = (int32_t)kid;
                            out[i._arg0] = pt; out[i._arg3] = make_scalar(AK_ROOT);
                        } else if(sq_type(val) == OT_CLOSURE) {
                            SQInteger fid = get_or_bind_free(key, _closure(val));
                            if(fid < 0) { hard_fail = true; break; }
                            AType pt; pt.kind = AK_PREP_FREE; pt.ref_id = (int32_t)fid;
                            out[i._arg0] = pt; out[i._arg3] = make_scalar(AK_ROOT);
                        } else { hard_fail = true; break; }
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
                        } else if(i._arg2 == 0 && u.owner_klass >= 0) {
                            // Inside a method: fallback lookup on _root (e.g. OoBstNode(...) or OoLruNode(...)).
                            SQObjectPtr val;
                            if(!_table(stack[0])->GetRaw(key, val)) { hard_fail = true; break; }
                            if(!record_root_fallback(u.owner_klass, u.closure, key)) { hard_fail = true; break; }
                            if(sq_type(val) == OT_CLASS) {
                                SQInteger kid = get_or_bind_class(_class(val), key);
                                if(kid < 0) { hard_fail = true; break; }
                                AType pt; pt.kind = AK_PREP_CTOR; pt.ref_id = (int32_t)kid;
                                out[i._arg0] = pt; out[i._arg3] = make_scalar(AK_ROOT);
                            } else if(sq_type(val) == OT_CLOSURE) {
                                SQInteger fid = get_or_bind_free(key, _closure(val));
                                if(fid < 0) { hard_fail = true; break; }
                                AType pt; pt.kind = AK_PREP_FREE; pt.ref_id = (int32_t)fid;
                                out[i._arg0] = pt; out[i._arg3] = make_scalar(AK_ROOT);
                            } else { hard_fail = true; break; }
                        } else { hard_fail = true; break; }
                    } else if(recv.kind == AK_ARR) {
                        AType pt; pt.kind = AK_PREP_ARR;
                        if(ks->_len == 6 && !memcmp(ks->_val, _SC("append"), 6)) { pt.ref_id = 0; arr_del_flags |= 1; }
                        else if(ks->_len == 3 && !memcmp(ks->_val, _SC("len"), 3)) { pt.ref_id = 1; arr_del_flags |= 2; }
                        else if(ks->_len == 4 && !memcmp(ks->_val, _SC("sort"), 4)) { pt.ref_id = 2; arr_del_flags |= 4; }
                        else { hard_fail = true; break; }
                        out[i._arg0] = pt; out[i._arg3] = recv;
                    } else if(recv.kind == AK_INT || recv.kind == AK_FLOAT) {
                        AType pt; pt.kind = AK_PREP_NUM;
                        if(ks->_len == 7 && !memcmp(ks->_val, _SC("tofloat"), 7)) {
                            pt.ref_id = 0; uses_float = true; add_num_binding(key);
                        } else if(ks->_len == 9 && !memcmp(ks->_val, _SC("tointeger"), 9)) {
                            pt.ref_id = 1; add_num_binding(key);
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
                    if(fn_t.kind == AK_PREP_CTOR) {
                        SQInteger kid = fn_t.ref_id;
                        SQInteger cuid = classes[kid].ctor_unit;
                        if(cuid >= 0) {
                            if(units[cuid].proto->_nparameters != i._arg3) { hard_fail = true; break; }
                            for(SQInteger a = 1; a < i._arg3; ++a) {
                                if(merge_type(units[cuid].param_types[a], u.state[ip][i._arg2 + a])) changed = true;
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
                                if(merge_type(units[muid].param_types[a], u.state[ip][i._arg2 + a])) changed = true;
                            }
                            merge_type(res_t, units[muid].ret_type);
                        }
                    } else if(fn_t.kind == AK_PREP_FREE) {
                        SQInteger fuid = fn_t.ref_id;
                        if(units[fuid].proto->_nparameters != i._arg3) { hard_fail = true; break; }
                        for(SQInteger a = 1; a < i._arg3; ++a) {
                            if(merge_type(units[fuid].param_types[a], u.state[ip][i._arg2 + a])) changed = true;
                        }
                        res_t = units[fuid].ret_type;
                    } else if(fn_t.kind == AK_PREP_ARR) {
                        auto arr_t = u.state[ip][i._arg2];
                        if(fn_t.ref_id == 0) { // append(val)
                            if(i._arg3 != 2 || arr_t.kind != AK_ARR) { hard_fail = true; break; }
                            auto vt = u.state[ip][i._arg2 + 1];
                            for(size_t s = 0; s < arr_elem_types.size(); ++s) {
                                if(arr_t.mask & (1u << s)) {
                                    if(merge_type(arr_elem_types[s], vt)) changed = true;
                                }
                            }
                            res_t = arr_t;
                        } else if(fn_t.ref_id == 1) { // len()
                            if(i._arg3 != 1 || arr_t.kind != AK_ARR) { hard_fail = true; break; }
                            res_t = make_scalar(AK_INT);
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
                        if(i._arg3 != 1) { hard_fail = true; break; }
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
                        auto rt = u.state[ip][i._arg1];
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
                    }
                };
                if(f.fallthrough) prop(ip + 1);
                if(f.target >= 0) prop(f.target);
            }
        }
    }
    if(hard_fail || changed || classes.empty()) {
        if(retry_transient) attempt.MarkTransient();
        return false;
    }

    // Validate converged types: root must return scalar; no conflicts; all sort comparators return AK_INT.
    auto root_ret = units[0].ret_type.kind;
    if(root_ret != AK_INT && root_ret != AK_FLOAT && root_ret != AK_BOOL) return false;
    if(root_ret == AK_FLOAT) uses_float = true;

    SQInteger max_fields = 0;
    for(const auto &ci : classes) {
        if((SQInteger)ci.binding.fields.size() > max_fields) max_fields = (SQInteger)ci.binding.fields.size();
        for(const auto &ft : ci.field_types) {
            if(ft.kind == AK_CONFLICT) return false;
            if(ft.kind == AK_FLOAT) uses_float = true;
        }
    }
    for(const auto &et : arr_elem_types) {
        if(et.kind == AK_CONFLICT) return false;
        if(et.kind == AK_FLOAT) uses_float = true;
    }
    for(const auto &vt : tbl_val_types) {
        if(vt.kind == AK_CONFLICT) return false;
        if(vt.kind == AK_FLOAT) uses_float = true;
    }
    for(size_t uid = 0; uid < units.size(); ++uid) {
        const auto &u = units[uid];
        if(u.ret_type.kind == AK_CONFLICT || u.ret_type.kind == AK_UNSET) return false;
        if(u.kind == U_ROOT && u.ret_type.kind == AK_VOID) return false;
        for(const auto &pt : u.param_types) if(pt.kind == AK_CONFLICT) return false;
        for(SQInteger ip = 0; ip < u.proto->_ninstructions; ++ip) {
            if(u.state[ip].empty()) continue;
            const auto &i = u.proto->_instructions[ip];
            for(SQInteger r = 0; r < u.proto->_stacksize; ++r) {
                if(u.analysis.facts[ip].reads.test(r)) {
                    auto rk = u.state[ip][r].kind;
                    if(rk == AK_CONFLICT || rk == AK_UNSET) return false;
                }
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

    // Build LLVM IR module!
    ensure_llvm_initialized();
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
                auto eq = lk == rk ? LLVMBuildICmp(b, LLVMIntEQ, lv, rv, "sb") : LLVMBuildFCmp(b, LLVMRealOEQ, a, z, "feq");
                auto lt = LLVMBuildAnd(b, LLVMBuildNot(b, eq, "neq"), LLVMBuildFCmp(b, LLVMRealOLT, a, z, "flt"), "lt");
                if(cmp_op == CMP_L) return lt;
                if(cmp_op == CMP_LE) return LLVMBuildOr(b, eq, lt, "le");
                if(cmp_op == CMP_GE) return LLVMBuildNot(b, lt, "ge");
                return LLVMBuildNot(b, LLVMBuildOr(b, eq, lt, "le"), "gt");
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
                    guard(LLVMBuildICmp(b, LLVMIntULT, rv, integer(64), "shr"));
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
                    truthy = LLVMBuildFCmp(b, LLVMRealONE, fv, LLVMConstReal(real, 0.0), "fnz");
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
                    is_short = LLVMBuildFCmp(b, i.op == _OP_AND ? LLVMRealOEQ : LLVMRealONE, fv, LLVMConstReal(real, 0.0), "fs");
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
                        call_res = (rk == AK_INT) ? v : LLVMBuildFPToSI(b, LLVMBuildBitCast(b, v, real, "fv"), word, "ti");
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
