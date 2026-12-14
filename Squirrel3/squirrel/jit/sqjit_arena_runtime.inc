// Private storage for closed object graphs. Handles survive backing-store growth.
struct SQJitArenaArr {
    SQInteger *data;
    SQInteger len;
    SQInteger cap;
    SQInteger inline_data[SQJIT_HAS_X64_NATIVE ? 32 : 16];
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
    size_t available;
    SQInteger obj_inline[1024];
    SQJitArenaArr arr_inline[32];
    SQJitArenaIntTbl tbl_inline[8];
};

static void arena_init(SQJitObjArena *a, SQInteger stride) {
    // Cap aggregate spill storage, including nested filled arrays. Individual
    // container limits alone allow a small loop to retain unbounded scratch.
    a->available = 64u << 20;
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

static bool arena_reserve(SQJitObjArena *a, size_t bytes) {
    if(bytes > a->available) return false;
    a->available -= bytes;
    return true;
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
    if(!arena_reserve(a, a->obj_mem == a->obj_inline ? bytes : bytes / 2)) return 0;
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

static void arena_init_array(SQJitArenaArr *arr) {
    arr->data = arr->inline_data;
    arr->len = 0;
    arr->cap = sizeof(arr->inline_data) / sizeof(arr->inline_data[0]);
}

static SQInteger arena_alloc_arr(SQJitObjArena *a) {
    if(a->arr_len >= a->arr_cap) {
        if(a->arr_cap >= (1 << 18)) return 0;
        SQInteger new_cap = a->arr_cap * 2;
        if(!arena_reserve(a, (a->arrs == a->arr_inline ? new_cap : a->arr_cap) * sizeof(SQJitArenaArr))) return 0;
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
    arena_init_array(arr);
    return idx;
}

static SQInteger arena_append_value(SQJitObjArena *a, SQJitArenaArr *arr, SQInteger val) {
    if(arr->len >= arr->cap) {
        if(arr->cap >= (1 << 20)) return 0;
        SQInteger new_cap = arr->cap * 2;
        if(!arena_reserve(a, (arr->data == arr->inline_data ? new_cap : arr->cap) * sizeof(SQInteger))) return 0;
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

static SQInteger arena_arr_append(SQJitObjArena *a, SQInteger arr_idx, SQInteger val) {
    if(arr_idx <= 0 || arr_idx >= a->arr_len) return 0;
    return arena_append_value(a, &a->arrs[arr_idx], val);
}

// The caller has checked the count and initialized a fresh descriptor.
static bool arena_fill_new(SQJitObjArena *a, SQJitArenaArr &arr, SQInteger count, SQInteger value) {
    if(count > arr.cap) {
        if(!arena_reserve(a, count * sizeof(SQInteger))) return false;
        auto *data = (SQInteger *)std::malloc(count * sizeof(SQInteger));
        if(!data) return false;
        arr.cap = count;
        arr.data = data;
    }
    arr.len = count;
    std::fill_n(arr.data, count, value);
    return true;
}

static SQInteger arena_filled_array(SQJitObjArena *a, SQInteger count, SQInteger value)
{
    if(count < 0 || count > (1 << 20)) return 0;
    auto id = arena_alloc_arr(a);
    if(!id) return 0;
    auto &arr = a->arrs[id];
    if(!arena_fill_new(a, arr, count, value)) return 0;
    return id;
}

static SQInteger arena_alloc_tbl(SQJitObjArena *a) {
    if(a->tbl_len >= a->tbl_cap) {
        if(a->tbl_cap >= (1 << 16)) return 0;
        SQInteger new_cap = a->tbl_cap * 2;
        if(!arena_reserve(a, (a->tbls == a->tbl_inline ? new_cap : a->tbl_cap) * sizeof(SQJitArenaIntTbl))) return 0;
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

template<size_t (*hash_key)(SQInteger) = arena_hash_int>
static SQInteger arena_tbl_rehash(SQJitObjArena *a, SQJitArenaIntTbl *t) {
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
            size_t slot = hash_key(tmp_keys[i]) & mask;
            while(ns[slot] == 1) slot = (slot + 1) & mask;
            nk[slot] = tmp_keys[i];
            nv[slot] = tmp_vals[i];
            ns[slot] = 1;
        }
        t->used = t->count;
        return 1;
    }
    if(!arena_reserve(a, (new_cap - (t->keys == t->inline_keys ? 0 : t->cap)) * (2*sizeof(SQInteger) + 1))) return 0;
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
        size_t slot = hash_key(t->keys[i]) & mask;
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
        if(!arena_tbl_rehash(a, t)) return 0;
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
        // Deletion keeps the key. A matching tombstone can be revived
        // immediately: every insertion probes past unrelated tombstones
        // and stops at the first matching key, so no later copy is live.
        if(t->keys[slot] == key) {
            t->count += (st == 2);
            t->states[slot] = 1;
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

static inline bool arena_length_matches(const SQObjectPtr &delegate, SQObjectType type) {
    SQObjectPtr target;
    if(sq_type(delegate) != OT_TABLE || !_table(delegate)->GetStr(_SC("len"), 3, target) ||
       sq_type(target) != OT_NATIVECLOSURE) return false;
    auto *fn = _nativeclosure(target);
    return !fn->_env && fn->IsLengthFor(type) && fn->_nparamscheck == 1 &&
        fn->_typecheck.size() == 1 && fn->_typecheck[0] == _RAW_TYPE(type);
}

// Match sqbaselib's heap order, including ties and inconsistent comparators.
// Both emitters restrict comparison to read-only leaves, so neither the
// descriptor nor its payload can move during the sort.
template<class Compare>
static bool arena_heap_sort(SQJitArenaArr &arr, Compare compare)
{
    auto *data = arr.data;
    auto sift = [&](SQInteger parent, SQInteger bottom) {
        while(parent * 2 <= bottom) {
            SQInteger child = parent * 2, order;
            if(child != bottom) {
                if(!compare(data[child], data[child + 1], order)) return false;
                if(order <= 0) ++child;
            }
            if(!compare(data[parent], data[child], order)) return false;
            if(order >= 0) break;
            if(parent == child) return false;
            std::swap(data[parent], data[child]);
            parent = child;
        }
        return true;
    };
    if(arr.len > 1) {
        for(SQInteger i = arr.len / 2; i >= 0; --i)
            if(!sift(i, arr.len - 1)) return false;
        for(SQInteger i = arr.len - 1; i >= 1; --i) {
            std::swap(data[0], data[i]);
            if(!sift(0, i - 1)) return false;
        }
    }
    return true;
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
    if((flags & 2) && (!check_arr_del(_SC("len"), [](SQNativeClosure *c) { return c->IsLengthFor(OT_ARRAY); }) ||
                       sq_type(ss->_array_len_closure) != OT_NATIVECLOSURE ||
                       !_nativeclosure(ss->_array_len_closure)->IsLengthFor(OT_ARRAY))) return 0;
    if((flags & 16) && !check_arr_del(_SC("clear"), sq_nativeclosure_is_array_clear)) return 0;
    if((flags & 4) && !check_arr_del(_SC("sort"), sq_nativeclosure_is_array_sort)) return 0;
    return 1;
}

static bool arena_snapshot_class(SQClass *c, const SQObjectPtr &key, SQJitClassBinding &b,
                                 bool literal_defaults) {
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
        if(t != OT_NULL && t != OT_INTEGER && t != OT_FLOAT && t != OT_BOOL &&
           !(literal_defaults && t == OT_STRING && _string(v)->_instringtable)) return false;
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
