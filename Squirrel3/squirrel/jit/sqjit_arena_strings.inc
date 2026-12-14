// Private, immutable strings. Views can point into a pinned literal, the
// caller's argument, or an older allocation. Never resize an existing page.
struct ArenaString {
    const SQChar *bytes;
    SQInteger length;
};

// The array belongs to this invocation. A zero return requests interpreter
// replay for an observable out-of-bounds access. Encode false/true as 1/2.
static SQInteger arena_scan(void *, const SQJitArenaArr *set, const ArenaString *text,
                            const SQByteScan *scan)
{
    if(!text->length) return 1 + scan->empty;
    for(SQInteger i = 0; i < text->length; ++i) {
        const unsigned char c = (unsigned char)text->bytes[i];
        unsigned rule = scan->accept[c], bit = SQByteScan::AcceptFalse;
        if(rule & SQByteScan::ReadsArray) {
            if(c >= set->len) return 0;
            if(set->data[c]) bit = SQByteScan::AcceptTrue;
        }
        if(!(rule & bit)) return 1 + scan->failed;
    }
    return 1 + scan->passed;
}

struct ArenaParts {
    ArenaString *items;
    SQInteger length;
};

struct ArenaExecution {
    SQJitObjArena storage;
    SQInteger failed;
    SQInteger next_compaction = 256;
    struct Page { Page *next; size_t size; };
    // Table keys have invocation lifetime. Their bytes must survive
    // scratch resets, even when a slice or conversion was the source.
    Page *key_pages = nullptr;
    size_t key_remaining = 0;
    struct Probe {
        const ArenaString *key;
        SQInteger table;
        size_t slot;
    } probe = {};

    // Deleting and reinserting short names should cost space proportional
    // to the live set. Use the old header as a free-list link.
    struct FreeKey { FreeKey *next; };
    FreeKey *free_keys[17] = {};
    void drop_key(ArenaString *key) {
        const size_t bin = (key->length + 7u) / 8;
        if(bin < sizeof(free_keys) / sizeof(*free_keys))
            free_keys[bin] = new(key) FreeKey{free_keys[bin]};
    }
    const ArenaString *save_key(const ArenaString *key) {
        if((SQUnsignedInteger)key->length > (64u << 20)) return nullptr;
        const size_t bin = (key->length + 7u) / 8;
        const size_t bytes = sizeof(ArenaString) + bin * 8;
        void *start;
        if(bin < sizeof(free_keys) / sizeof(*free_keys) && free_keys[bin]) {
            start = free_keys[bin];
            free_keys[bin] = free_keys[bin]->next;
        } else {
            if(bytes > key_remaining) {
                const size_t size = std::max<size_t>(bytes, 4096);
                if(!arena_reserve(&storage, sizeof(Page) + size)) return nullptr;
                void *mem = std::malloc(sizeof(Page) + size);
                if(!mem) return nullptr;
                key_pages = new(mem) Page{key_pages, size};
                key_remaining = size;
            }
            key_remaining -= bytes;
            start = reinterpret_cast<unsigned char *>(key_pages + 1) + key_remaining;
        }
        auto *data = reinterpret_cast<SQChar *>(static_cast<unsigned char *>(start) + sizeof(ArenaString));
        if(key->length) std::memcpy(data, key->bytes, key->length);
        return new(start) ArenaString{data, key->length};
    }

    Page *pages = nullptr;
    Page **unused = &pages;
    size_t used = 0;
    size_t capacity = sizeof(local);
    alignas(8) unsigned char local[2048];
    unsigned char *data = local;
    struct Cursor {
        Page **unused;
        size_t used, capacity;
        unsigned char *data;
    } checkpoint = {};

    ~ArenaExecution() {
        while(key_pages) {
            auto *page = key_pages;
            key_pages = page->next;
            std::free(page);
        }
        while(pages) {
            auto *page = pages;
            pages = page->next;
            std::free(page);
        }
    }
    // Keep page management out of the hot path shared by slices, case
    // conversion and concatenation. Most reservations fit the current page.
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((noinline))
#endif
    bool next_page(size_t bytes) {
        // Keep pages in allocation order. After a reset a repeated
        // sequence of requests reuses every page from the last trip.
        auto **link = unused;
        while(*link && (*link)->size < bytes) link = &(*link)->next;
        Page *page = *link;
        if(page) {
            *link = page->next;
        } else {
            const size_t size = std::max<size_t>(bytes, 16384);
            if(!arena_reserve(&storage, size + sizeof(Page))) return false;
            auto *mem = std::malloc(size + sizeof(Page));
            if(!mem) return false;
            page = new(mem) Page{nullptr, size};
        }
        page->next = *unused;
        *unused = page;
        unused = &page->next;
        data = reinterpret_cast<unsigned char *>(page) + sizeof(Page);
        used = 0;
        capacity = page->size;
        return true;
    }
    void *reserve(size_t bytes) {
        if(bytes > (64u << 20)) return nullptr;
        bytes = (bytes + 7u) & ~size_t(7);
        if(bytes > capacity - used && !next_page(bytes)) return nullptr;
        auto *result = data + used;
        used += bytes;
        return result;
    }
    ArenaString *view(const SQChar *start, SQInteger len) {
        void *p = reserve(sizeof(ArenaString));
        return p ? new(p) ArenaString{start, len} : nullptr;
    }
    // Owned strings need both a header and bytes. Reserve them together
    // so a short-lived conversion takes a single bump of the page cursor.
    ArenaString *owned(SQInteger len, SQChar *&bytes) {
        if((SQUnsignedInteger)len > ((64u << 20) - sizeof(ArenaString)) / sizeof(SQChar)) return nullptr;
        auto *p = static_cast<unsigned char *>(reserve(sizeof(ArenaString) + len * sizeof(SQChar)));
        if(!p) return nullptr;
        bytes = reinterpret_cast<SQChar *>(p + sizeof(ArenaString));
        return new(p) ArenaString{bytes, len};
    }
    SQChar *buffer(SQInteger len) {
        if((SQUnsignedInteger)len > (64u << 20)) return nullptr;
        return static_cast<SQChar *>(reserve((size_t)len * sizeof(SQChar)));
    }
};

// Only scalar words and pinned literal pointers can be stored here. Private
// rows never change length and remain valid until the enclosing call exits.
static SQInteger *arena_fixed(ArenaExecution *exec, SQInteger count, const SQInteger *source)
{
    const size_t bytes = (size_t)count * sizeof(SQInteger);
    auto *row = static_cast<SQInteger *>(exec->reserve(bytes));
    if(row && source) std::memcpy(row, source, bytes);
    return row;
}


static void arena_text_reset(ArenaExecution *exec)
{
    exec->probe.key = nullptr;
    exec->unused = &exec->pages;
    exec->used = 0;
    exec->capacity = sizeof(exec->local);
    exec->data = exec->local;
}

// The first visit pins the prefix. Only pages after its cursor can be
// relinked by next_page(), so this also works when setup spans many pages.
static void arena_text_iteration(ArenaExecution *exec)
{
    exec->probe.key = nullptr;
    auto &mark = exec->checkpoint;
    if(!mark.unused) {
        mark = {exec->unused, exec->used, exec->capacity, exec->data};
        return;
    }
    exec->unused = mark.unused;
    exec->used = mark.used;
    exec->capacity = mark.capacity;
    exec->data = mark.data;
}

static SQInteger arena_text_equal(ArenaExecution *, const ArenaString *a, const ArenaString *b)
{
    return a == b || (a->length == b->length && !std::memcmp(a->bytes, b->bytes, a->length));
}

// find uses C-string semantics starting at the given offset, even if a
// previous byte was NUL. Views need not have a terminating byte of their own.
// Keep the tight byte scan aligned as other compiler passes grow or shrink.
#if defined(__GNUC__) || defined(__clang__)
__attribute__((aligned(64)))
#endif
static SQInteger arena_text_find(ArenaExecution *, const ArenaString *s, const ArenaString *needle, SQInteger start)
{
    if((SQUnsignedInteger)start >= (SQUnsignedInteger)s->length) return -1;
    if(needle->length == 0 || !needle->bytes[0]) return start;
    const char *p = s->bytes + start;
    const char *end = s->bytes + s->length;
    const char first = needle->bytes[0];
    if(needle->length == 1) {
        while(p != end && *p && *p != first) ++p;
        return p != end && *p == first ? p - s->bytes : -1;
    }
    const auto *nul = static_cast<const char *>(std::memchr(needle->bytes, 0, needle->length));
    const auto length = nul ? nul - needle->bytes : needle->length;
    while(end - p >= length) {
        auto *hit = static_cast<const char *>(std::memchr(p, first, end - p - length + 1));
        if(!hit || std::memchr(p, 0, hit - p)) break;
        if(!std::memcmp(hit, needle->bytes, length)) return hit - s->bytes;
        p = hit + 1;
    }
    return -1;
}

template<int transform>
static const ArenaString *arena_text_range(ArenaExecution *exec, const ArenaString *s, SQInteger first, SQInteger last)
{
    if(first < 0) first += s->length;
    if(last < 0) last += s->length;
    if(first < 0 || last < first || last > s->length) return nullptr;
    if(!transform) {
        if(first == 0 && last == s->length) return s;
        return exec->view(s->bytes + first, last - first);
    }
    if(first == last) return s;
    SQChar *bytes;
    auto *result = exec->owned(s->length, bytes);
    if(!result) return nullptr;
    if(first) std::memcpy(bytes, s->bytes, first);
    const unsigned base = transform > 0 ? 'A' : 'a';
    for(SQInteger i = first; i < last; ++i) {
        auto ch = (unsigned char)s->bytes[i];
        bytes[i] = (unsigned)(ch - base) < 26 ? (SQChar)(ch ^ 32) : s->bytes[i];
    }
    if(last < s->length) std::memcpy(bytes + last, s->bytes + last, s->length - last);
    return result;
}

static const ArenaString *arena_text_integer(ArenaExecution *exec, SQInteger n)
{
    SQUnsignedInteger value = n < 0 ? 0 - (SQUnsignedInteger)n : (SQUnsignedInteger)n;
    SQChar *end;
    auto *result = exec->owned(20, end);
    if(!result) return nullptr;
    end += 20;
    auto *start = end;
    do {
        *--start = (SQChar)('0' + value % 10);
        value /= 10;
    } while(value);
    if(n < 0) *--start = '-';
    result->bytes = start;
    result->length = end - start;
    return result;
}

static const ArenaString *arena_text_concat(ArenaExecution *exec, const ArenaString *a, const ArenaString *b)
{
    if(!a->length) return b;
    if(!b->length) return a;
    if(a->length > (64 << 20) - b->length) return nullptr;
    SQChar *bytes;
    auto *result = exec->owned(a->length + b->length, bytes);
    if(!result) return nullptr;
    std::memcpy(bytes, a->bytes, a->length);
    std::memcpy(bytes + a->length, b->bytes, b->length);
    return result;
}

// The standard library's global split stops at the first NUL and omits
// the trailing empty field, including when skipempty is false.
static const ArenaParts *arena_text_split(ArenaExecution *exec, const ArenaString *s, const ArenaString *seps, SQInteger skip)
{
    if(!seps->length || s->length > (1 << 20)) return nullptr;
    auto *mem = exec->reserve(sizeof(ArenaParts));
    auto *items = exec->reserve((s->length + 1) * sizeof(ArenaString));
    if(!mem || !items) return nullptr;
    auto *parts = new(mem) ArenaParts{new(items) ArenaString[s->length + 1], 0};
    const auto *first = s->bytes, *p = first;
    const auto *end = p + s->length;
    for(; p != end && *p; ++p) {
        if(seps->length == 1 ? *p != seps->bytes[0] : !std::memchr(seps->bytes, *p, seps->length)) continue;
        if(!skip || first != p) parts->items[parts->length++] = {first, p - first};
        first = p + 1;
    }
    if(first != p) parts->items[parts->length++] = {first, p - first};
    return parts;
}

template<typename Item>
static const ArenaString *arena_join(ArenaExecution *exec, SQInteger length, const ArenaString *separator, Item item_at)
{
    const ArenaString comma{_SC(","), 1};
    if(!separator) separator = &comma;
    SQInteger size = 0;
    for(SQInteger i = 0; i < length; ++i) {
        if(i && separator->length > (64 << 20) - size) return nullptr;
        if(i) size += separator->length;
        const auto n = item_at(i).length;
        if(n > (64 << 20) - size) return nullptr;
        size += n;
    }
    if(!size) return exec->view(_SC(""), 0);
    auto *bytes = exec->buffer(size);
    if(!bytes) return nullptr;
    auto *p = bytes;
    for(SQInteger i = 0; i < length; ++i) {
        if(i && separator->length == 1) {
            *p++ = separator->bytes[0];
        } else if(i && separator->length) {
            std::memcpy(p, separator->bytes, separator->length);
            p += separator->length;
        }
        const auto &item = item_at(i);
        if(item.length) std::memcpy(p, item.bytes, item.length);
        p += item.length;
    }
    return exec->view(bytes, size);
}

static const ArenaString *arena_text_join(ArenaExecution *exec, const ArenaParts *parts, const ArenaString *separator)
{
    return arena_join(exec, parts->length, separator,
        [&](SQInteger i) -> const ArenaString & { return parts->items[i]; });
}

static const ArenaString *arena_array_join(ArenaExecution *exec, SQInteger id, const ArenaString *separator)
{
    if(id <= 0 || id >= exec->storage.arr_len) return nullptr;
    const auto &array = exec->storage.arrs[id];
    return arena_join(exec, array.len, separator, [&](SQInteger i) -> const ArenaString & {
        return *(const ArenaString *)(uintptr_t)array.data[i];
    });
}

// A table populated only with literals can keep its dense layout. A
// computed read compares content without changing that representation.
static SQInteger arena_text_lookup(ArenaExecution *exec, SQInteger id, const ArenaString *key, SQInteger *out)
{
    if(id <= 0 || id >= exec->storage.tbl_len) return 0;
    auto &t = exec->storage.tbls[id];
    for(SQInteger i = 0; i < t.cap; ++i) {
        if(t.states[i] == 1 && arena_text_equal(exec, key, (const ArenaString *)(uintptr_t)t.keys[i])) {
            if(out) *out = t.vals[i];
            return 1;
        }
    }
    return 0;
}

// Hash the complete, length-delimited byte sequence, including embedded
// NULs. The same function handles a new view and a saved key during growth.
static size_t arena_text_hash(SQInteger address)
{
    const auto *s = (const ArenaString *)(uintptr_t)address;
    const uint64_t multiplier = 11400714819323198485ULL;
    const auto *p = s->bytes;
    SQInteger n = s->length;
    uint64_t hash = (uint64_t)n;
    // Overlap the final word with the previous word on short tails.
    // Every load stays inside the view, even without a trailing NUL.
    if(n >= 8) {
        while(n > 8) {
            uint64_t word;
            std::memcpy(&word, p, 8);
            hash = (hash ^ word) * multiplier;
            p += 8;
            n -= 8;
        }
        uint64_t tail;
        std::memcpy(&tail, p + n - 8, 8);
        hash ^= tail;
    } else if(n >= 4) {
        uint32_t lo, hi;
        std::memcpy(&lo, p, 4);
        std::memcpy(&hi, p + n - 4, 4);
        hash ^= ((uint64_t)hi << 32) | lo;
    } else if(n) {
        hash |= (uint64_t)(unsigned char)p[0] << 8;
        hash |= (uint64_t)(unsigned char)p[n/2] << 16;
        hash |= (uint64_t)(unsigned char)p[n-1] << 24;
    }
    hash ^= hash >> 29;
    hash *= multiplier;
    return (size_t)(hash ^ (hash >> 32));
}

template<SQOpcode op>
static SQInteger arena_text_table(ArenaExecution *exec, SQInteger id, const ArenaString *key, SQInteger arg)
{
    auto &a = exec->storage;
    if(id <= 0 || id >= a.tbl_len) return 0;
    auto &t = a.tbls[id];
    auto &probe = exec->probe;
    size_t slot;
    // Descriptors are immutable until the next scratch reset. Reuse a
    // probe for a following get or write, including the insertion point
    // after a failed membership test. Resizing invalidates both results.
    if(op == _OP_NEWSLOT && t.used * 4 >= t.cap * 3) {
        if(!arena_tbl_rehash<arena_text_hash>(&a, &t)) return 0;
        probe.key = nullptr;
    }
    if(probe.key == key && probe.table == id) {
        slot = probe.slot;
    } else {
        const size_t mask = t.cap - 1;
        slot = arena_text_hash((SQInteger)(uintptr_t)key) & mask;
        size_t first_tomb = t.cap;
        while(t.states[slot]) {
            if(t.states[slot] == 1) {
                auto *saved = (const ArenaString *)(uintptr_t)t.keys[slot];
                if(arena_text_equal(exec, saved, key)) break;
            } else if(first_tomb == (size_t)t.cap) first_tomb = slot;
            slot = (slot + 1) & mask;
        }
        if(!t.states[slot] && first_tomb != (size_t)t.cap) slot = first_tomb;
        probe = {key, id, slot};
    }
    if(t.states[slot] != 1) {
        if(op != _OP_NEWSLOT) return 0;
        auto *saved = exec->save_key(key);
        if(!saved) return 0;
        if(!t.states[slot]) ++t.used;
        t.keys[slot] = (SQInteger)(uintptr_t)saved;
        t.states[slot] = 1;
        ++t.count;
    }
    if(op == _OP_SET || op == _OP_NEWSLOT) t.vals[slot] = arg;
    else if(op != _OP_EXISTS) {
        *(SQInteger *)(uintptr_t)arg = t.vals[slot];
        if(op == _OP_DELETE) {
            exec->drop_key((ArenaString *)(uintptr_t)t.keys[slot]);
            t.keys[slot] = 0;
            t.states[slot] = 2;
            --t.count;
            probe.key = nullptr;
        }
    }
    return 1;
}

template<class Plan>
static bool arena_text_methods_match(SQSharedState *ss, const SQObjectPtr &root,
                                     unsigned text_methods, const SQObjectPtr &split_key)
{
    auto matches = [](const SQObjectPtr &obj, SQInteger arity, std::initializer_list<SQInteger> types,
                      bool (*is_builtin)(SQNativeClosure *)) {
        if(sq_type(obj) != OT_NATIVECLOSURE) return false;
        auto *fn = _nativeclosure(obj);
        if(fn->_env || fn->_nparamscheck != arity || fn->_typecheck.size() != types.size() ||
           !is_builtin(fn)) return false;
        unsigned i = 0;
        for(auto type : types) if(fn->_typecheck[i++] != type) return false;
        return true;
    };
    auto string_method = [&](const SQChar *name, SQInteger arity, SQInteger second, bool (*pred)(SQNativeClosure *)) {
        SQObjectPtr obj;
        return sq_type(ss->_string_default_delegate) == OT_TABLE &&
            _table(ss->_string_default_delegate)->GetStr(name, scstrlen(name), obj) &&
            matches(obj, arity, {_RT_STRING, second, _RT_INTEGER | _RT_FLOAT}, pred);
    };
    const SQInteger num = _RT_INTEGER | _RT_FLOAT;
    SQObjectPtr obj;
    if((text_methods & (1u << Plan::TEXT_FIND)) &&
       !string_method(_SC("find"), -2, _RT_STRING, sq_nativeclosure_is_string_find)) return false;
    if((text_methods & (1u << Plan::TEXT_SLICE)) &&
       !string_method(_SC("slice"), -1, num, sq_nativeclosure_is_string_slice)) return false;
    if((text_methods & (1u << Plan::TEXT_LOWER)) &&
       !string_method(_SC("tolower"), -1, num, sq_nativeclosure_is_string_tolower)) return false;
    if((text_methods & (1u << Plan::TEXT_UPPER)) &&
       !string_method(_SC("toupper"), -1, num, sq_nativeclosure_is_string_toupper)) return false;
    if((text_methods & (1u << Plan::TEXT_INTEGER)) &&
       (sq_type(ss->_number_default_delegate) != OT_TABLE ||
        !_table(ss->_number_default_delegate)->GetStr(_SC("tostring"), 8, obj) ||
        !matches(obj, 1, {-1}, sq_nativeclosure_is_default_tostring))) return false;
    if((text_methods & ((1u << Plan::TEXT_JOIN) | (1u << Plan::TEXT_ARRAY_JOIN))) &&
       (sq_type(ss->_array_default_delegate) != OT_TABLE ||
        !_table(ss->_array_default_delegate)->GetStr(_SC("join"), 4, obj) ||
        !matches(obj, -1, {_RT_ARRAY, _RT_STRING}, sq_nativeclosure_is_array_join))) return false;
    if((text_methods & (1u << Plan::TEXT_SPLIT)) &&
       (sq_type(root) != OT_TABLE || !_table(root)->GetRaw(split_key, obj) ||
        !matches(obj, -3, {-1, _RT_STRING, _RT_STRING, _RT_BOOL},
                 [](SQNativeClosure *fn) { return fn->_function == sq_std_string_split_fn(); }))) return false;
    return true;
}
