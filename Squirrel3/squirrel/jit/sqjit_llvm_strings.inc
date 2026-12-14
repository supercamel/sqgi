// LLVM local string & string-array compiler pass.
// Included by sqjit_backend_llvm.cpp inside the anonymous namespace.

struct SQJitStrView {
    const char *ptr;
    SQInteger len;
};

struct SQJitStrBuf {
    const char *ptr;
    SQInteger len;
    char *heap_buf;
    SQInteger heap_cap;
    char inline_buf[128];
};

struct SQJitStrVec {
    SQJitStrView *items;
    SQInteger len;
    SQInteger cap;
    SQJitStrView *heap_items;
    SQInteger heap_cap;
    SQJitStrView inline_items[16];
    char *backing_heap;
    SQInteger backing_cap;
    char backing_inline[128];
};

static inline bool str_is_owned(const SQJitStrBuf *b) {
    return b->ptr == b->inline_buf || (b->heap_buf && b->ptr == b->heap_buf);
}

static char *str_ensure(SQJitStrBuf *b, SQInteger need, bool preserve_existing) {
    if(need <= 128) {
        if(preserve_existing && b->ptr != b->inline_buf && b->len > 0) {
            std::memmove(b->inline_buf, b->ptr, (size_t)b->len);
        }
        b->ptr = b->inline_buf;
        return b->inline_buf;
    }
    if(b->heap_buf && need <= b->heap_cap) {
        if(preserve_existing && b->ptr != b->heap_buf && b->len > 0) {
            std::memmove(b->heap_buf, b->ptr, (size_t)b->len);
        }
        b->ptr = b->heap_buf;
        return b->heap_buf;
    }
    SQInteger new_cap = b->heap_cap > 0 ? b->heap_cap : 256;
    while(new_cap < need) {
        if(new_cap > (SQInteger)(SIZE_MAX / 2)) return nullptr;
        new_cap *= 2;
    }
    char *nb = nullptr;
    if(preserve_existing && b->heap_buf && b->ptr == b->heap_buf) {
        nb = (char *)std::realloc(b->heap_buf, (size_t)new_cap);
        if(!nb) return nullptr;
    } else {
        nb = (char *)std::malloc((size_t)new_cap);
        if(!nb) return nullptr;
        if(preserve_existing && b->len > 0) {
            std::memcpy(nb, b->ptr, (size_t)b->len);
        }
        if(b->heap_buf) std::free(b->heap_buf);
    }
    b->heap_buf = nb;
    b->heap_cap = new_cap;
    b->ptr = nb;
    return nb;
}

static void str_destroy(SQJitStrBuf *b) {
    if(b->heap_buf) {
        std::free(b->heap_buf);
        b->heap_buf = nullptr;
        b->heap_cap = 0;
    }
}

static SQInteger str_move(SQJitStrBuf *dst, const SQJitStrBuf *src) {
    if(dst == src) return 1;
    if(!str_is_owned(src)) {
        dst->ptr = src->ptr;
        dst->len = src->len;
        return 1;
    }
    char *out = str_ensure(dst, src->len, false);
    if(!out) return 0;
    if(src->len > 0) std::memcpy(out, src->ptr, (size_t)src->len);
    dst->len = src->len;
    return 1;
}

static SQInteger str_append(SQJitStrBuf *dst, const SQJitStrBuf *rhs) {
    SQInteger rlen = rhs->len;
    if(rlen == 0) return 1;
    if(dst->len == 0 && !str_is_owned(rhs)) {
        dst->ptr = rhs->ptr;
        dst->len = rlen;
        return 1;
    }
    SQInteger olen = dst->len;
    SQInteger nlen = olen + rlen;
    if(dst == rhs) {
        char *out = str_ensure(dst, nlen, true);
        if(!out) return 0;
        std::memcpy(out + olen, out, (size_t)rlen);
        dst->len = nlen;
        return 1;
    }
    if(dst->ptr == dst->inline_buf && nlen <= 128) {
        std::memcpy(dst->inline_buf + olen, rhs->ptr, (size_t)rlen);
        dst->len = nlen;
        return 1;
    }
    if(dst->heap_buf && dst->ptr == dst->heap_buf && nlen <= dst->heap_cap) {
        std::memcpy(dst->heap_buf + olen, rhs->ptr, (size_t)rlen);
        dst->len = nlen;
        return 1;
    }
    char *out = str_ensure(dst, nlen, true);
    if(!out) return 0;
    std::memcpy(out + olen, rhs->ptr, (size_t)rlen);
    dst->len = nlen;
    return 1;
}

static SQInteger str_concat(SQJitStrBuf *dst, const SQJitStrBuf *lhs, const SQJitStrBuf *rhs) {
    if(dst == lhs) return str_append(dst, rhs);
    SQInteger llen = lhs->len, rlen = rhs->len;
    if(llen == 0) return str_move(dst, rhs);
    if(rlen == 0) return str_move(dst, lhs);
    SQInteger nlen = llen + rlen;
    if(dst == rhs) {
        // rhs may live in dst's buffer; move rhs right after ensuring capacity.
        char *out = str_ensure(dst, nlen, true);
        if(!out) return 0;
        std::memmove(out + llen, out, (size_t)rlen);
        std::memcpy(out, lhs->ptr, (size_t)llen);
        dst->len = nlen;
        return 1;
    }
    char *out = str_ensure(dst, nlen, false);
    if(!out) return 0;
    std::memcpy(out, lhs->ptr, (size_t)llen);
    std::memcpy(out + llen, rhs->ptr, (size_t)rlen);
    dst->len = nlen;
    return 1;
}

static SQInteger format_int_digits(SQInteger val, char *end) {
    uint64_t u = val < 0 ? (uint64_t)(-(val + 1)) + 1 : (uint64_t)val;
    char *p = end;
    do {
        *--p = (char)('0' + (u % 10));
        u /= 10;
    } while(u != 0);
    if(val < 0) *--p = '-';
    return (SQInteger)(end - p);
}

static SQInteger str_from_int(SQJitStrBuf *dst, SQInteger val) {
    char tmp[32];
    SQInteger len = format_int_digits(val, tmp + sizeof(tmp));
    std::memcpy(dst->inline_buf, tmp + sizeof(tmp) - len, (size_t)len);
    dst->ptr = dst->inline_buf;
    dst->len = len;
    return 1;
}

static SQInteger str_concat_int(SQJitStrBuf *dst, const SQJitStrBuf *lhs, SQInteger val) {
    char tmp[32];
    SQInteger rlen = format_int_digits(val, tmp + sizeof(tmp));
    const char *rptr = tmp + sizeof(tmp) - rlen;
    SQInteger llen = lhs->len;
    SQInteger nlen = llen + rlen;
    char *out = str_ensure(dst, nlen, dst == lhs);
    if(!out) return 0;
    if(dst != lhs && llen > 0) std::memcpy(out, lhs->ptr, (size_t)llen);
    std::memcpy(out + llen, rptr, (size_t)rlen);
    dst->len = nlen;
    return 1;
}

// find and split stop at NUL. A slice can end before the next terminator.
static SQInteger str_prefix_len(const char *p, SQInteger len) {
    if(!len) return 0;
    auto *end = static_cast<const char *>(std::memchr(p, 0, (size_t)len));
    return end ? end - p : len;
}

static SQInteger str_find(const SQJitStrBuf *hay, const SQJitStrBuf *needle, SQInteger start) {
    SQInteger hlen = hay->len;
    if(start < 0 || start >= hlen) return -1;
    if(!needle->len || !needle->ptr[0]) return start;
    const char *h = hay->ptr + start;
    if(needle->len == 1) {
        // A delimiter near the start should not require scanning the rest
        // of the string for a possible terminator on every search.
        const char *end = hay->ptr + hlen;
        while(h != end && *h && *h != needle->ptr[0]) ++h;
        return h != end && *h == needle->ptr[0] ? h - hay->ptr : -1;
    }
    SQInteger nlen = str_prefix_len(needle->ptr, needle->len);
    if(nlen > hlen - start) return -1;
    const char *limit = hay->ptr + hlen - nlen + 1;
    const char *cur = h;
    unsigned char first = (unsigned char)needle->ptr[0];
    while(cur < limit) {
        const void *hit = std::memchr(cur, first, (size_t)(limit - cur));
        if(!hit || std::memchr(cur, 0, (const char *)hit - cur)) return -1;
        const char *cand = (const char *)hit;
        if(std::memcmp(cand + 1, needle->ptr + 1, (size_t)(nlen - 1)) == 0) {
            return (SQInteger)(cand - hay->ptr);
        }
        cur = cand + 1;
    }
    return -1;
}

static SQInteger str_slice(SQJitStrBuf *dst, const SQJitStrBuf *src, SQInteger sidx, SQInteger eidx, SQInteger has_eidx) {
    SQInteger slen = src->len;
    if(!has_eidx) eidx = slen;
    if(sidx < 0) sidx += slen;
    if(eidx < 0) eidx += slen;
    if(sidx < 0 || eidx < sidx || eidx > slen) return 0;
    SQInteger rlen = eidx - sidx;
    if(!str_is_owned(src)) {
        dst->ptr = src->ptr + sidx;
        dst->len = rlen;
        return 1;
    }
    if(dst == src) {
        char *buf = (char *)dst->ptr;
        if(sidx > 0 && rlen > 0) std::memmove(buf, buf + sidx, (size_t)rlen);
        dst->len = rlen;
        return 1;
    }
    char *out = str_ensure(dst, rlen, false);
    if(!out) return 0;
    if(rlen > 0) std::memcpy(out, src->ptr + sidx, (size_t)rlen);
    dst->len = rlen;
    return 1;
}

static SQInteger str_tolower(SQJitStrBuf *dst, const SQJitStrBuf *src) {
    SQInteger len = src->len;
    if(len == 0) { dst->ptr = ""; dst->len = 0; return 1; }
    const char *s = src->ptr;
    char *out = str_ensure(dst, len, dst == src);
    if(!out) return 0;
    if(dst == src) s = out;
    for(SQInteger i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        out[i] = (char)((c >= 'A' && c <= 'Z') ? (c + ('a' - 'A')) : c);
    }
    dst->len = len;
    return 1;
}

static SQInteger str_toupper(SQJitStrBuf *dst, const SQJitStrBuf *src) {
    SQInteger len = src->len;
    if(len == 0) { dst->ptr = ""; dst->len = 0; return 1; }
    const char *s = src->ptr;
    char *out = str_ensure(dst, len, dst == src);
    if(!out) return 0;
    if(dst == src) s = out;
    for(SQInteger i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        out[i] = (char)((c >= 'a' && c <= 'z') ? (c - ('a' - 'A')) : c);
    }
    dst->len = len;
    return 1;
}

static SQInteger str_eq(const SQJitStrBuf *a, const SQJitStrBuf *b) {
    if(a->len != b->len) return 0;
    if(a->len == 0 || a->ptr == b->ptr) return 1;
    return std::memcmp(a->ptr, b->ptr, (size_t)a->len) == 0 ? 1 : 0;
}

static SQInteger str_eq_lit(const SQJitStrBuf *a, const char *p, SQInteger len) {
    if(a->len != len) return 0;
    if(len == 0 || a->ptr == p) return 1;
    return std::memcmp(a->ptr, p, (size_t)len) == 0 ? 1 : 0;
}

static void strvec_init(SQJitStrVec *v) {
    v->items = v->inline_items;
    v->len = 0;
    v->cap = 16;
    v->heap_items = nullptr;
    v->heap_cap = 0;
    v->backing_heap = nullptr;
    v->backing_cap = 0;
}

static void strvec_destroy(SQJitStrVec *v) {
    if(v->heap_items) { std::free(v->heap_items); v->heap_items = nullptr; }
    if(v->backing_heap) { std::free(v->backing_heap); v->backing_heap = nullptr; }
}

static bool strvec_push(SQJitStrVec *v, const char *p, SQInteger len) {
    if(v->len == v->cap) {
        SQInteger new_cap = v->cap * 2;
        SQJitStrView *ni = nullptr;
        if(v->heap_items) {
            ni = (SQJitStrView *)std::realloc(v->heap_items, (size_t)new_cap * sizeof(SQJitStrView));
            if(!ni) return false;
        } else {
            ni = (SQJitStrView *)std::malloc((size_t)new_cap * sizeof(SQJitStrView));
            if(!ni) return false;
            std::memcpy(ni, v->inline_items, (size_t)v->len * sizeof(SQJitStrView));
        }
        v->heap_items = ni;
        v->heap_cap = new_cap;
        v->items = ni;
        v->cap = new_cap;
    }
    v->items[v->len].ptr = p;
    v->items[v->len].len = len;
    v->len++;
    return true;
}

static SQInteger strvec_split(SQJitStrVec *dst, const SQJitStrBuf *src, const SQJitStrBuf *seps, SQInteger skipempty) {
    if(seps->len == 0) return 0;
    dst->len = 0;
    const char *base = src->ptr;
    SQInteger slen = str_prefix_len(base, src->len);
    if(!slen) return 1;
    if(str_is_owned(src) && slen > 0) {
        char *backing = dst->backing_inline;
        if(slen > 128) {
            if(dst->backing_cap < slen) {
                SQInteger ncap = dst->backing_cap > 0 ? dst->backing_cap : 256;
                while(ncap < slen) ncap *= 2;
                char *nb = (char *)std::realloc(dst->backing_heap, (size_t)ncap);
                if(!nb) return 0;
                dst->backing_heap = nb;
                dst->backing_cap = ncap;
            }
            backing = dst->backing_heap;
        }
        std::memcpy(backing, src->ptr, (size_t)slen);
        base = backing;
    }
    const char *start = base;
    const char *end_ptr = base + slen;
    if(seps->len == 1) {
        unsigned char sep0 = (unsigned char)seps->ptr[0];
        while(start < end_ptr) {
            const void *hit = std::memchr(start, sep0, (size_t)(end_ptr - start));
            if(!hit) break;
            const char *h = (const char *)hit;
            if(!skipempty || h != start) {
                if(!strvec_push(dst, start, (SQInteger)(h - start))) return 0;
            }
            start = h + 1;
        }
        if(start < end_ptr) {
            if(!strvec_push(dst, start, (SQInteger)(end_ptr - start))) return 0;
        }
        return 1;
    }
    const char *cur = start;
    while(cur < end_ptr) {
        char c = *cur;
        bool is_sep = false;
        for(SQInteger i = 0; i < seps->len; ++i) {
            if(c == seps->ptr[i]) { is_sep = true; break; }
        }
        if(is_sep) {
            if(!skipempty || cur != start) {
                if(!strvec_push(dst, start, (SQInteger)(cur - start))) return 0;
            }
            start = cur + 1;
        }
        cur++;
    }
    if(cur != start) {
        if(!strvec_push(dst, start, (SQInteger)(cur - start))) return 0;
    }
    return 1;
}

static SQInteger strvec_join(SQJitStrBuf *dst, const SQJitStrVec *vec, const SQJitStrBuf *sep) {
    SQInteger count = vec->len;
    if(count == 0) { dst->ptr = ""; dst->len = 0; return 1; }
    SQInteger seplen = sep->len;
    SQInteger total = seplen * (count - 1);
    for(SQInteger i = 0; i < count; ++i) total += vec->items[i].len;
    if(total == 0) { dst->ptr = ""; dst->len = 0; return 1; }
    // Handle dst == sep by copying sep to a tiny stack buffer if needed.
    char sep_stack[64];
    const char *sep_ptr = sep->ptr;
    if(dst == sep && seplen > 0) {
        if(seplen <= (SQInteger)sizeof(sep_stack)) {
            std::memcpy(sep_stack, sep->ptr, (size_t)seplen);
            sep_ptr = sep_stack;
        } else {
            return 0;
        }
    }
    char *out = str_ensure(dst, total, false);
    if(!out) return 0;
    char *p = out;
    for(SQInteger i = 0; i < count; ++i) {
        if(i > 0 && seplen > 0) {
            std::memcpy(p, sep_ptr, (size_t)seplen);
            p += seplen;
        }
        SQInteger ilen = vec->items[i].len;
        if(ilen > 0) {
            std::memcpy(p, vec->items[i].ptr, (size_t)ilen);
            p += ilen;
        }
    }
    dst->len = total;
    return 1;
}

static SQInteger lit_arr_join(SQJitStrBuf *dst, const SQJitStrView *items, SQInteger count, const SQJitStrBuf *sep) {
    SQJitStrVec tmp;
    tmp.items = const_cast<SQJitStrView *>(items);
    tmp.len = count;
    return strvec_join(dst, &tmp, sep);
}

struct SQJitStrIntEntry {
    const char *ptr;
    SQInteger len;
    uint64_t hash;
    SQInteger val;
    SQInteger vlen;
    uint8_t owned;
    uint8_t vkind; // 0=int, 1=str view, 2=owned heap str, 3=owned NumericVector*
};

struct SQJitStrIntTable {
    SQJitStrIntEntry *entries;
    SQInteger mask;
    SQInteger count;
    SQJitStrIntEntry *heap_entries;
    uint8_t has_owned_keys;
    uint8_t has_owned_vals;
    SQJitStrIntEntry inline_entries[32];
};

static inline uint64_t strtbl_hash(const char *p, SQInteger len) {
    uint64_t h = 14695981039346656037ULL ^ (uint64_t)len;
    for(SQInteger i = 0; i < len; ++i) {
        h ^= (unsigned char)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static inline bool strtbl_key_eq(const SQJitStrIntEntry &e, const char *p, SQInteger len, uint64_t h) {
    return e.hash == h && e.len == len && (e.ptr == p || len == 0 || std::memcmp(e.ptr, p, (size_t)len) == 0);
}

static void strtbl_init(SQJitStrIntTable *t) {
    t->entries = t->inline_entries;
    t->mask = 31;
    t->count = 0;
    t->heap_entries = nullptr;
    t->has_owned_keys = 0;
    t->has_owned_vals = 0;
    for(SQInteger i = 0; i < 32; ++i) t->inline_entries[i].ptr = nullptr;
}

static void strtbl_free_entry_val(SQJitStrIntEntry &e) {
    if(e.vkind == 2 && e.val) {
        std::free((void *)(uintptr_t)e.val);
        e.val = 0;
        e.vkind = 0;
    } else if(e.vkind == 3 && e.val) {
        NumericVector *nv = (NumericVector *)(uintptr_t)e.val;
        vector_destroy(nv);
        std::free(nv);
        e.val = 0;
        e.vkind = 0;
    }
}

static void strtbl_free_owned_keys(SQJitStrIntTable *t) {
    if(!t->has_owned_keys && !t->has_owned_vals) return;
    SQInteger cap = t->mask + 1;
    for(SQInteger i = 0; i < cap; ++i) {
        if(!t->entries[i].ptr) continue;
        if(t->entries[i].owned) {
            std::free((void *)t->entries[i].ptr);
            t->entries[i].owned = 0;
        }
        if(t->entries[i].vkind >= 2) strtbl_free_entry_val(t->entries[i]);
    }
    t->has_owned_keys = 0;
    t->has_owned_vals = 0;
}

static void strtbl_clear(SQJitStrIntTable *t) {
    strtbl_free_owned_keys(t);
    SQInteger cap = t->mask + 1;
    for(SQInteger i = 0; i < cap; ++i) t->entries[i].ptr = nullptr;
    t->count = 0;
}

static void strtbl_destroy(SQJitStrIntTable *t) {
    strtbl_free_owned_keys(t);
    if(t->heap_entries) {
        std::free(t->heap_entries);
        t->heap_entries = nullptr;
    }
}

static bool strtbl_grow(SQJitStrIntTable *t) {
    SQInteger old_cap = t->mask + 1;
    if(old_cap > (SQInteger)(SIZE_MAX / (2 * sizeof(SQJitStrIntEntry)))) return false;
    SQInteger new_cap = old_cap * 2;
    SQJitStrIntEntry *ne = (SQJitStrIntEntry *)std::malloc((size_t)new_cap * sizeof(SQJitStrIntEntry));
    if(!ne) return false;
    for(SQInteger i = 0; i < new_cap; ++i) ne[i].ptr = nullptr;
    SQInteger nmask = new_cap - 1;
    for(SQInteger i = 0; i < old_cap; ++i) {
        if(!t->entries[i].ptr) continue;
        SQInteger pos = (SQInteger)(t->entries[i].hash & (uint64_t)nmask);
        while(ne[pos].ptr) pos = (pos + 1) & nmask;
        ne[pos] = t->entries[i];
    }
    if(t->heap_entries) std::free(t->heap_entries);
    t->heap_entries = ne;
    t->entries = ne;
    t->mask = nmask;
    return true;
}

static SQInteger strtbl_newslot(SQJitStrIntTable *t, const char *p, SQInteger len, SQInteger val, SQInteger copy_key) {
    uint64_t h = strtbl_hash(p, len);
    SQInteger mask = t->mask;
    SQJitStrIntEntry *entries = t->entries;
    SQInteger pos = (SQInteger)(h & (uint64_t)mask);
    while(entries[pos].ptr) {
        if(strtbl_key_eq(entries[pos], p, len, h)) {
            entries[pos].val = val;
            return 1;
        }
        pos = (pos + 1) & mask;
    }
    if((t->count + 1) * 4 >= (mask + 1) * 3) {
        if(!strtbl_grow(t)) return 0;
        mask = t->mask;
        entries = t->entries;
        pos = (SQInteger)(h & (uint64_t)mask);
        while(entries[pos].ptr) pos = (pos + 1) & mask;
    }
    const char *stored_ptr = p;
    uint8_t owned = 0;
    if(copy_key) {
        char *dup = (char *)std::malloc((size_t)(len > 0 ? len : 1));
        if(!dup) return 0;
        if(len > 0) std::memcpy(dup, p, (size_t)len);
        stored_ptr = dup;
        owned = 1;
        t->has_owned_keys = 1;
    }
    entries[pos].ptr = stored_ptr;
    entries[pos].len = len;
    entries[pos].hash = h;
    entries[pos].val = val;
    entries[pos].vlen = 0;
    entries[pos].owned = owned;
    entries[pos].vkind = 0;
    t->count++;
    return 1;
}

static SQInteger strtbl_set(SQJitStrIntTable *t, const char *p, SQInteger len, SQInteger val) {
    uint64_t h = strtbl_hash(p, len);
    SQInteger mask = t->mask;
    SQJitStrIntEntry *entries = t->entries;
    SQInteger pos = (SQInteger)(h & (uint64_t)mask);
    while(entries[pos].ptr) {
        if(strtbl_key_eq(entries[pos], p, len, h)) {
            entries[pos].val = val;
            return 1;
        }
        pos = (pos + 1) & mask;
    }
    return 0;
}

static SQInteger strtbl_get(const SQJitStrIntTable *t, const char *p, SQInteger len, SQInteger *out_val) {
    uint64_t h = strtbl_hash(p, len);
    SQInteger mask = t->mask;
    const SQJitStrIntEntry *entries = t->entries;
    SQInteger pos = (SQInteger)(h & (uint64_t)mask);
    while(entries[pos].ptr) {
        if(strtbl_key_eq(entries[pos], p, len, h)) {
            *out_val = entries[pos].val;
            return 1;
        }
        pos = (pos + 1) & mask;
    }
    return 0;
}

static SQInteger strtbl_exists(const SQJitStrIntTable *t, const char *p, SQInteger len) {
    uint64_t h = strtbl_hash(p, len);
    SQInteger mask = t->mask;
    const SQJitStrIntEntry *entries = t->entries;
    SQInteger pos = (SQInteger)(h & (uint64_t)mask);
    while(entries[pos].ptr) {
        if(strtbl_key_eq(entries[pos], p, len, h)) return 1;
        pos = (pos + 1) & mask;
    }
    return 0;
}

static SQInteger strtbl_delete(SQJitStrIntTable *t, const char *p, SQInteger len, SQInteger *out_val) {
    uint64_t h = strtbl_hash(p, len);
    SQInteger mask = t->mask;
    SQJitStrIntEntry *entries = t->entries;
    SQInteger pos = (SQInteger)(h & (uint64_t)mask);
    while(entries[pos].ptr) {
        if(strtbl_key_eq(entries[pos], p, len, h)) {
            *out_val = entries[pos].val;
            if(entries[pos].owned) std::free((void *)entries[pos].ptr);
            // Backward-shift deletion keeps probe clusters compact with zero tombstones.
            SQInteger hole = pos;
            SQInteger cur = (hole + 1) & mask;
            while(entries[cur].ptr) {
                SQInteger home = (SQInteger)(entries[cur].hash & (uint64_t)mask);
                if(((cur - home) & mask) >= ((cur - hole) & mask)) {
                    entries[hole] = entries[cur];
                    hole = cur;
                }
                cur = (cur + 1) & mask;
            }
            entries[hole].ptr = nullptr;
            entries[hole].owned = 0;
            t->count--;
            return 1;
        }
        pos = (pos + 1) & mask;
    }
    return 0;
}

static SQInteger strtbl_store_str_entry(SQJitStrIntTable *t, SQJitStrIntEntry &e, const char *vp, SQInteger vl, SQInteger copy_val) {
    strtbl_free_entry_val(e);
    if(copy_val) {
        char *dup = (char *)std::malloc((size_t)(vl > 0 ? vl : 1));
        if(!dup) return 0;
        if(vl > 0) std::memcpy(dup, vp, (size_t)vl);
        e.val = (SQInteger)(uintptr_t)dup;
        e.vlen = vl;
        e.vkind = 2;
        t->has_owned_vals = 1;
    } else {
        e.val = (SQInteger)(uintptr_t)vp;
        e.vlen = vl;
        e.vkind = 1;
    }
    return 1;
}

static SQInteger strtbl_newslot_str(SQJitStrIntTable *t, const char *p, SQInteger len, const char *vp, SQInteger vl, SQInteger copy_key, SQInteger copy_val) {
    uint64_t h = strtbl_hash(p, len);
    SQInteger mask = t->mask;
    SQJitStrIntEntry *entries = t->entries;
    SQInteger pos = (SQInteger)(h & (uint64_t)mask);
    while(entries[pos].ptr) {
        if(strtbl_key_eq(entries[pos], p, len, h)) return strtbl_store_str_entry(t, entries[pos], vp, vl, copy_val);
        pos = (pos + 1) & mask;
    }
    if((t->count + 1) * 4 >= (mask + 1) * 3) {
        if(!strtbl_grow(t)) return 0;
        mask = t->mask; entries = t->entries;
        pos = (SQInteger)(h & (uint64_t)mask);
        while(entries[pos].ptr) pos = (pos + 1) & mask;
    }
    const char *stored_ptr = p;
    uint8_t owned = 0;
    if(copy_key) {
        char *dup = (char *)std::malloc((size_t)(len > 0 ? len : 1));
        if(!dup) return 0;
        if(len > 0) std::memcpy(dup, p, (size_t)len);
        stored_ptr = dup; owned = 1; t->has_owned_keys = 1;
    }
    entries[pos].ptr = stored_ptr; entries[pos].len = len; entries[pos].hash = h;
    entries[pos].val = 0; entries[pos].vlen = 0; entries[pos].owned = owned; entries[pos].vkind = 0;
    if(!strtbl_store_str_entry(t, entries[pos], vp, vl, copy_val)) {
        if(owned) std::free((void *)stored_ptr);
        entries[pos].ptr = nullptr;
        return 0;
    }
    t->count++;
    return 1;
}

static SQInteger strtbl_set_str(SQJitStrIntTable *t, const char *p, SQInteger len, const char *vp, SQInteger vl, SQInteger copy_val) {
    uint64_t h = strtbl_hash(p, len);
    SQInteger mask = t->mask;
    SQJitStrIntEntry *entries = t->entries;
    SQInteger pos = (SQInteger)(h & (uint64_t)mask);
    while(entries[pos].ptr) {
        if(strtbl_key_eq(entries[pos], p, len, h)) return strtbl_store_str_entry(t, entries[pos], vp, vl, copy_val);
        pos = (pos + 1) & mask;
    }
    return 0;
}

static SQInteger strtbl_get_str(const SQJitStrIntTable *t, const char *p, SQInteger len, const char **out_vp, SQInteger *out_vl) {
    uint64_t h = strtbl_hash(p, len);
    SQInteger mask = t->mask;
    const SQJitStrIntEntry *entries = t->entries;
    SQInteger pos = (SQInteger)(h & (uint64_t)mask);
    while(entries[pos].ptr) {
        if(strtbl_key_eq(entries[pos], p, len, h)) {
            *out_vp = (const char *)(uintptr_t)entries[pos].val;
            *out_vl = entries[pos].vlen;
            return 1;
        }
        pos = (pos + 1) & mask;
    }
    return 0;
}

static NumericVector *clone_numvec(const NumericVector *src) {
    NumericVector *nv = (NumericVector *)std::malloc(sizeof(NumericVector));
    if(!nv) return nullptr;
    vector_init(nv);
    if(src->size > 0) {
        if(!vector_init_fill(nv, (SQInteger)src->size, 0)) { vector_destroy(nv); std::free(nv); return nullptr; }
        std::memcpy(nv->data, src->data, (size_t)src->size * sizeof(SQInteger));
    }
    return nv;
}

static SQInteger strtbl_newslot_arr(SQJitStrIntTable *t, const char *p, SQInteger len, const NumericVector *src, SQInteger copy_key) {
    uint64_t h = strtbl_hash(p, len);
    SQInteger mask = t->mask;
    SQJitStrIntEntry *entries = t->entries;
    SQInteger pos = (SQInteger)(h & (uint64_t)mask);
    while(entries[pos].ptr) {
        if(strtbl_key_eq(entries[pos], p, len, h)) {
            NumericVector *nv = clone_numvec(src);
            if(!nv) return 0;
            strtbl_free_entry_val(entries[pos]);
            entries[pos].val = (SQInteger)(uintptr_t)nv;
            entries[pos].vkind = 3;
            t->has_owned_vals = 1;
            return 1;
        }
        pos = (pos + 1) & mask;
    }
    if((t->count + 1) * 4 >= (mask + 1) * 3) {
        if(!strtbl_grow(t)) return 0;
        mask = t->mask; entries = t->entries;
        pos = (SQInteger)(h & (uint64_t)mask);
        while(entries[pos].ptr) pos = (pos + 1) & mask;
    }
    NumericVector *nv = clone_numvec(src);
    if(!nv) return 0;
    const char *stored_ptr = p;
    uint8_t owned = 0;
    if(copy_key) {
        char *dup = (char *)std::malloc((size_t)(len > 0 ? len : 1));
        if(!dup) { vector_destroy(nv); std::free(nv); return 0; }
        if(len > 0) std::memcpy(dup, p, (size_t)len);
        stored_ptr = dup; owned = 1; t->has_owned_keys = 1;
    }
    entries[pos].ptr = stored_ptr; entries[pos].len = len; entries[pos].hash = h;
    entries[pos].val = (SQInteger)(uintptr_t)nv; entries[pos].vlen = 0;
    entries[pos].owned = owned; entries[pos].vkind = 3;
    t->has_owned_vals = 1;
    t->count++;
    return 1;
}

static NumericVector *strtbl_get_arr(const SQJitStrIntTable *t, const char *p, SQInteger len) {
    uint64_t h = strtbl_hash(p, len);
    SQInteger mask = t->mask;
    const SQJitStrIntEntry *entries = t->entries;
    SQInteger pos = (SQInteger)(h & (uint64_t)mask);
    while(entries[pos].ptr) {
        if(strtbl_key_eq(entries[pos], p, len, h)) return (NumericVector *)(uintptr_t)entries[pos].val;
        pos = (pos + 1) & mask;
    }
    return nullptr;
}

struct SQJitIntArr2D {
    NumericVector **rows;
    SQInteger size;
    SQInteger cap;
    NumericVector *inline_rows[32];
};

static void arr2d_init(SQJitIntArr2D *a) {
    a->rows = a->inline_rows;
    a->size = 0;
    a->cap = 32;
}

static void arr2d_free_rows(SQJitIntArr2D *a) {
    for(SQInteger i = 0; i < a->size; ++i) {
        if(a->rows[i]) {
            vector_destroy(a->rows[i]);
            std::free(a->rows[i]);
            a->rows[i] = nullptr;
        }
    }
}

static void arr2d_destroy(SQJitIntArr2D *a) {
    arr2d_free_rows(a);
    if(a->rows && a->rows != a->inline_rows) {
        std::free(a->rows);
        a->rows = a->inline_rows;
    }
    a->size = 0;
    a->cap = 32;
}

static SQInteger arr2d_init_null(SQJitIntArr2D *a, SQInteger count) {
    if(count < 0 || (SQUnsignedInteger)count > SIZE_MAX / sizeof(NumericVector *)) return 0;
    arr2d_free_rows(a);
    if(count > a->cap) {
        NumericVector **nr = (NumericVector **)std::malloc((size_t)count * sizeof(NumericVector *));
        if(!nr) return 0;
        if(a->rows && a->rows != a->inline_rows) std::free(a->rows);
        a->rows = nr;
        a->cap = count;
    }
    for(SQInteger i = 0; i < count; ++i) a->rows[i] = nullptr;
    a->size = count;
    return 1;
}

static SQInteger arr2d_set_row(SQJitIntArr2D *a, SQInteger idx, const NumericVector *src) {
    if((SQUnsignedInteger)idx >= (SQUnsignedInteger)a->size) return 0;
    NumericVector *nv = clone_numvec(src);
    if(!nv) return 0;
    if(a->rows[idx]) {
        vector_destroy(a->rows[idx]);
        std::free(a->rows[idx]);
    }
    a->rows[idx] = nv;
    return 1;
}

static NumericVector *arr2d_get_row(const SQJitIntArr2D *a, SQInteger idx) {
    if((SQUnsignedInteger)idx >= (SQUnsignedInteger)a->size) return nullptr;
    return a->rows[idx];
}

enum StrMethodKind : uint8_t {
    SM_NONE = 0,
    SM_STR_LEN,
    SM_STR_FIND,
    SM_STR_SLICE,
    SM_STR_TOLOWER,
    SM_STR_TOUPPER,
    SM_INT_TOSTRING,
    SM_ARR_LEN,
    SM_ARR_JOIN,
    SM_IARR_APPEND,
    SM_IARR_FILTER,
    SM_IARR_MAP,
    SM_IARR_REDUCE,
    SM_TBL_LEN,
    SM_ROOT_SPLIT,
    SM_ROOT_ARRAY,
    SM_SUB_CALL
};

enum StrGuardMask : uint32_t {
    SG_STR_LEN     = 1u << 0,
    SG_STR_FIND    = 1u << 1,
    SG_STR_SLICE   = 1u << 2,
    SG_STR_TOLOWER = 1u << 3,
    SG_STR_TOUPPER = 1u << 4,
    SG_INT_TOSTR   = 1u << 5,
    SG_ARR_LEN     = 1u << 6,
    SG_ARR_JOIN    = 1u << 7,
    SG_ROOT_SPLIT  = 1u << 8,
    SG_ROOT_ARRAY  = 1u << 9,
    SG_TBL_LEN     = 1u << 10,
    SG_ARR_APPEND  = 1u << 11,
    SG_ARR_FILTER  = 1u << 12,
    SG_ARR_MAP     = 1u << 13,
    SG_ARR_REDUCE  = 1u << 14
};

struct StrArtifact {
    std::shared_ptr<sqgi_llvm::SharedJit> shared_jit;
    LLVMOrcResourceTrackerRef rt = nullptr;
    std::vector<SQObjectPtr> pinned_strings;
    std::vector<SQJitScalarBinding> bindings;
    std::vector<std::vector<SQJitStrView>> lit_arrays;
    SQObjectPtr split_key;
    SQObjectPtr array_key;
    uint32_t guard_mask = 0;
    ~StrArtifact() { if(shared_jit && rt) shared_jit->remove_rt(rt); }
    static void release(void *p) { delete static_cast<StrArtifact *>(p); }
};

static SQInteger str_guards_ok(StrArtifact *art, SQSharedState *ss, SQObjectPtr *stack, SQClosure *closure) {
    if(!art || !ss || !stack || !closure || closure->_env) return 0;
    if(!art->bindings.empty()) {
        if(sq_type(stack[0]) != OT_TABLE) return 0;
        for(const auto &b : art->bindings) {
            SQObjectPtr val;
            if(!_table(stack[0])->GetRaw(b.key, val) || sq_type(val) != OT_CLOSURE ||
               _closure(val) != _closure(_weakref(b.target)->_obj)) return 0;
        }
    }
    uint32_t m = art->guard_mask;
    auto check_del = [](const SQObjectPtr &del, const SQChar *name, bool (*pred)(SQNativeClosure *)) -> bool {
        SQObjectPtr val;
        if(sq_type(del) != OT_TABLE) return false;
        if(!_table(del)->GetStr(name, (SQInteger)scstrlen(name), val)) return false;
        return sq_type(val) == OT_NATIVECLOSURE && !_nativeclosure(val)->_env && pred(_nativeclosure(val));
    };
    if((m & SG_STR_LEN) && !check_del(ss->_string_default_delegate, _SC("len"), [](SQNativeClosure *c) { return c->IsLengthFor(OT_STRING); })) return 0;
    if((m & SG_STR_FIND) && !check_del(ss->_string_default_delegate, _SC("find"), sq_nativeclosure_is_string_find)) return 0;
    if((m & SG_STR_SLICE) && !check_del(ss->_string_default_delegate, _SC("slice"), sq_nativeclosure_is_string_slice)) return 0;
    if((m & SG_STR_TOLOWER) && !check_del(ss->_string_default_delegate, _SC("tolower"), sq_nativeclosure_is_string_tolower)) return 0;
    if((m & SG_STR_TOUPPER) && !check_del(ss->_string_default_delegate, _SC("toupper"), sq_nativeclosure_is_string_toupper)) return 0;
    if((m & SG_INT_TOSTR) && !check_del(ss->_number_default_delegate, _SC("tostring"), sq_nativeclosure_is_default_tostring)) return 0;
    if((m & SG_ARR_LEN) && !check_del(ss->_array_default_delegate, _SC("len"), [](SQNativeClosure *c) { return c->IsLengthFor(OT_ARRAY); })) return 0;
    if((m & SG_ARR_JOIN) && !check_del(ss->_array_default_delegate, _SC("join"), sq_nativeclosure_is_array_join)) return 0;
    if((m & SG_ARR_APPEND) && !check_del(ss->_array_default_delegate, _SC("append"), sq_nativeclosure_is_array_append)) return 0;
    if((m & SG_ARR_FILTER) && !check_del(ss->_array_default_delegate, _SC("filter"), sq_nativeclosure_is_array_filter)) return 0;
    if((m & SG_ARR_MAP) && !check_del(ss->_array_default_delegate, _SC("map"), sq_nativeclosure_is_array_map)) return 0;
    if((m & SG_ARR_REDUCE) && !check_del(ss->_array_default_delegate, _SC("reduce"), sq_nativeclosure_is_array_reduce)) return 0;
    if((m & SG_TBL_LEN) && !check_del(ss->_table_default_delegate, _SC("len"), [](SQNativeClosure *c) { return c->IsLengthFor(OT_TABLE); })) return 0;
    if(m & SG_ROOT_SPLIT) {
        if(sq_type(stack[0]) != OT_TABLE) return 0;
        SQObjectPtr val;
        if(!_table(stack[0])->GetRaw(art->split_key, val) || sq_type(val) != OT_NATIVECLOSURE ||
           _nativeclosure(val)->_env || _nativeclosure(val)->_function != sq_std_string_split_fn()) return 0;
    }
    if(m & SG_ROOT_ARRAY) {
        if(sq_type(stack[0]) != OT_TABLE) return 0;
        SQObjectPtr val;
        if(!_table(stack[0])->GetRaw(art->array_key, val) || sq_type(val) != OT_NATIVECLOSURE ||
           _nativeclosure(val)->_env || !sq_nativeclosure_is_base_array(_nativeclosure(val))) return 0;
    }
    return 1;
}

static SQInteger read_cursor_param(SQObjectPtr *stack, SQInteger param, SQInteger *out_val) {
    if(!stack || sq_type(stack[param]) != OT_ARRAY) return 0;
    SQArray *a = _array(stack[param]);
    if(a->Size() != 1 || sq_type(a->_values[0]) != OT_INTEGER) return 0;
    *out_val = _integer(a->_values[0]);
    return 1;
}

static void write_cursor_param(SQObjectPtr *stack, SQInteger param, SQInteger val) {
    SQArray *a = _array(stack[param]);
    a->_values[0] = val;
}

static bool lit_eq_str(const SQObjectPtr &lit, const char *name) {
    if(sq_type(lit) != OT_STRING) return false;
    size_t n = std::strlen(name);
    return (size_t)_string(lit)->_len == n && std::memcmp(_stringval(lit), name, n) == 0;
}

enum StrParamKind : uint8_t { PK_INT = 0, PK_BOOL = 1, PK_STR = 2, PK_CURSOR = 3, PK_INT_ARR = 4 };

enum StrValKind : uint8_t {
    VK_NONE = 0,
    VK_INT,
    VK_OPT_INT, // int >= 0 or -1 for null (result of string.find)
    VK_NULL,
    VK_STR,
    VK_LIT_ARR,
    VK_STR_VEC,
    VK_INT_ARR,
    VK_INT_ARR_2D,
    VK_STR_TBL,
    VK_STR_STR_TBL,
    VK_STR_ARR_TBL,
    VK_CURSOR,
    VK_CLOSURE,
    VK_PREP
};

struct StrSlotInfo {
    // Different owners meet at a control-flow join. Reusing any matching
    // local buffer while that reference is live could overwrite its contents.
    // Keep this distinct from -1 for borrowed parameters and container rows.
    static constexpr SQInteger joined_owner = -2;
    bool may_use_buffer(StrValKind type, SQInteger slot) const {
        return kind == type && (aux == slot || aux == joined_owner);
    }

    StrValKind kind;
    SQInteger aux;    // lit_arr id for VK_LIT_ARR, owner slot for VK_INT_ARR, StrMethodKind for VK_PREP
    SQInteger sub_id; // sub-callee index for VK_PREP with SM_SUB_CALL
    StrSlotInfo(StrValKind k = VK_NONE, SQInteger a = -1, SQInteger s = -1) : kind(k), aux(a), sub_id(s) {}
    bool operator==(const StrSlotInfo &o) const { return kind == o.kind && aux == o.aux && sub_id == o.sub_id; }
    bool operator!=(const StrSlotInfo &o) const { return !(*this == o); }
};

struct LocalStringPlan;

struct LocalStringSubCallee {
    SQObjectPtr key;
    SQClosure *closure = nullptr;
    SQFunctionProto *local_proto = nullptr;
    bool analyzed = false;
    std::unique_ptr<LocalStringPlan> plan;
    SQInteger lit_array_offset = 0;
    LLVMTypeRef fn_type = nullptr;
    LLVMValueRef fn_val = nullptr;
    std::vector<unsigned> param_index;
};

struct LocalStringPlan {
    SQFunctionProto *proto = nullptr;
    SQObjectPtr proto_keepalive;
    std::vector<StrParamKind> param_kinds;
    std::vector<uint8_t> newobj_kind;
    std::vector<SQInteger> newobj_to_arr;
    std::vector<SQInteger> table_order;
    std::vector<uint8_t> append_kind;
    std::vector<std::vector<SQJitStrView>> lit_arrays;
    std::vector<std::vector<StrSlotInfo>> state;
    std::vector<StrMethodKind> call_method;
    std::vector<SQInteger> call_lit_arr_id;
    std::vector<SQInteger> call_sub_id;
    std::vector<SQJitScalarBinding> bindings;
    std::vector<LocalStringSubCallee> sub_callees;
    uint32_t guard_mask = 0;
    SQObjectPtr split_key;
    SQObjectPtr array_key;
    bool has_string_feature = false;
    bool has_self_calls = false;
    bool returns_void = false;
    std::vector<bool> slot_needs_str;
    std::vector<bool> slot_needs_vec;
    std::vector<bool> slot_needs_iarr;
    std::vector<bool> slot_owns_iarr;
    std::vector<bool> slot_needs_arr2d;
    std::vector<bool> slot_owns_arr2d;
    std::vector<bool> slot_needs_tbl;
    std::vector<bool> slot_owns_tbl;
    std::vector<bool> slot_needs_int;
    std::vector<bool> slot_mutated_str;
    std::vector<bool> slot_str_needs_buf;
};

static void append_unique_binding(std::vector<SQJitScalarBinding> &dst, const SQJitScalarBinding &b) {
    for(const auto &ex : dst) {
        if(sq_type(ex.key) == sq_type(b.key) && _rawval(ex.key) == _rawval(b.key)) return;
    }
    dst.push_back(b);
}

static bool param_is_cursor_only(SQFunctionProto *sp, SQInteger param_slot) {
    if(!sp || param_slot <= 0 || param_slot >= sp->_nparameters) return false;
    SQBytecodeAnalysis a;
    if(!a.Build(sp->_instructions, sp->_ninstructions, sp->_stacksize)) return false;
    bool seen_use = false;
    for(SQInteger ip = 0; ip < sp->_ninstructions; ++ip) {
        const auto &i = sp->_instructions[ip];
        if(a.facts[ip].writes.test(param_slot)) return false;
        if(!a.facts[ip].reads.test(param_slot)) continue;
        seen_use = true;
        if(i.op == _OP_GETK && i._arg2 == param_slot) {
            if(i._arg1 < 0 || i._arg1 >= sp->_nliterals ||
               sq_type(sp->_literals[i._arg1]) != OT_INTEGER || _integer(sp->_literals[i._arg1]) != 0)
                return false;
        } else if((i.op == _OP_GET || i.op == _OP_SET) && i._arg1 == param_slot) {
            // Check index register is constant 0 in the same basic block.
            SQInteger reg = i._arg2;
            bool ok0 = false;
            for(SQInteger at = ip - 1; at >= 0; --at) {
                if(a.leaders[at + 1]) break;
                if(!a.facts[at].writes.test(reg)) continue;
                const auto &op = sp->_instructions[at];
                if(op.op == _OP_LOADINT && op._arg0 == reg && op._arg1 == 0) ok0 = true;
                else if(op.op == _OP_LOAD && op._arg0 == reg && op._arg1 >= 0 && op._arg1 < sp->_nliterals &&
                        sq_type(sp->_literals[op._arg1]) == OT_INTEGER && _integer(sp->_literals[op._arg1]) == 0) ok0 = true;
                break;
            }
            if(!ok0) return false;
        } else if(i.op == _OP_MOVE || i.op == _OP_DMOVE) {
            // Passing param_slot as an argument to another call (e.g. mutual/self recursion).
            continue;
        } else {
            return false;
        }
    }
    return seen_use;
}

static bool analyze_local_strings(SQFunctionProto *p, SQObjectPtr *stack,
                                  const std::vector<StrParamKind> &param_kinds,
                                  bool allow_sub_calls, bool require_feature,
                                  LocalStringPlan &plan,
                                  LocalStringPlan *root_plan_ptr = nullptr) {
    LocalStringPlan &root_plan = root_plan_ptr ? *root_plan_ptr : plan;
    bool is_sub_body = (root_plan_ptr != nullptr);
    if(!p || p->_bgenerator || p->_varparams || p->_ndefaultparams || p->_noutervalues ||
       p->_ninstructions <= 0 || p->_ninstructions > 512 || p->_stacksize <= 0 ||
       p->_stacksize > 192 || p->_nparameters < 1 || p->_nparameters > SQJitLeafPlan::MAX_PARAMETERS ||
       p->_nparameters > p->_stacksize || (SQInteger)param_kinds.size() != p->_nparameters) {
        return false;
    }
    plan.proto = p;
    plan.param_kinds = param_kinds;

    SQBytecodeAnalysis analysis;
    if(!analysis.Build(p->_instructions, p->_ninstructions, p->_stacksize)) return false;

    // Discover constant string-literal arrays vs local integer arrays (NEWOBJ NOT_ARRAY + APPENDARRAY).
    // newobj_kind[ip]: 0=none, 1=lit string array (id in newobj_to_arr), 2=local int array
    auto &newobj_kind = plan.newobj_kind;
    auto &newobj_to_arr = plan.newobj_to_arr;
    auto &append_kind = plan.append_kind;
    auto &lit_arrays = plan.lit_arrays;
    std::vector<SQInteger> newslot_key(p->_ninstructions, -1);
    newobj_kind.assign(p->_ninstructions, 0);
    newobj_to_arr.assign(p->_ninstructions, -1);
    append_kind.assign(p->_ninstructions, 0);
    lit_arrays.clear();
    {
        std::vector<SQInteger> cur_arr_ip(p->_stacksize, -1);
        std::vector<SQInteger> cur_str_lit(p->_stacksize, -1);
        for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
            if(analysis.leaders[ip]) {
                cur_arr_ip.assign(p->_stacksize, -1);
                cur_str_lit.assign(p->_stacksize, -1);
            }
            const auto &i = p->_instructions[ip];
            if(i.op == _OP_NEWSLOT) newslot_key[ip] = cur_str_lit[i._arg2];
            if(i.op == _OP_NEWOBJ) {
                if(i._arg3 == NOT_ARRAY) {
                    cur_arr_ip[i._arg0] = ip;
                    cur_str_lit[i._arg0] = -1;
                } else if(i._arg3 == NOT_TABLE) {
                    newobj_kind[ip] = 3;
                    cur_arr_ip[i._arg0] = -1;
                    cur_str_lit[i._arg0] = -1;
                } else {
                    return false;
                }
            } else if(i.op == _OP_APPENDARRAY) {
                SQInteger origin = cur_arr_ip[i._arg0];
                if(origin < 0) return false;
                bool is_str_elem = false;
                SQInteger str_lit_idx = -1;
                if(i._arg2 == AAT_LITERAL && i._arg1 >= 0 && i._arg1 < p->_nliterals &&
                   sq_type(p->_literals[i._arg1]) == OT_STRING) {
                    is_str_elem = true; str_lit_idx = i._arg1;
                } else if(i._arg2 == AAT_STACK && i._arg1 >= 0 && i._arg1 < p->_stacksize &&
                          cur_str_lit[i._arg1] >= 0) {
                    is_str_elem = true; str_lit_idx = cur_str_lit[i._arg1];
                }
                if(is_str_elem) {
                    if(newobj_kind[origin] == 2) return false;
                    if(newobj_kind[origin] == 0) {
                        SQInteger id = (SQInteger)lit_arrays.size();
                        if(id >= 16) return false;
                        lit_arrays.emplace_back();
                        newobj_kind[origin] = 1;
                        newobj_to_arr[origin] = id;
                    }
                    SQString *s = _string(p->_literals[str_lit_idx]);
                    lit_arrays[newobj_to_arr[origin]].push_back({s->_val, s->_len});
                    append_kind[ip] = 1;
                } else {
                    bool is_int_elem = (i._arg2 == AAT_INT || i._arg2 == AAT_BOOL || i._arg2 == AAT_STACK ||
                        (i._arg2 == AAT_LITERAL && i._arg1 >= 0 && i._arg1 < p->_nliterals &&
                         (sq_type(p->_literals[i._arg1]) == OT_INTEGER || sq_type(p->_literals[i._arg1]) == OT_BOOL)));
                    if(!is_int_elem || newobj_kind[origin] == 1) return false;
                    newobj_kind[origin] = 2;
                    append_kind[ip] = 2;
                }
            } else if(i.op == _OP_LOAD || i.op == _OP_DLOAD) {
                cur_arr_ip[i._arg0] = -1;
                cur_str_lit[i._arg0] = (i._arg1 >= 0 && i._arg1 < p->_nliterals && sq_type(p->_literals[i._arg1]) == OT_STRING) ? i._arg1 : -1;
                if(i.op == _OP_DLOAD) {
                    cur_arr_ip[i._arg2] = -1;
                    cur_str_lit[i._arg2] = (i._arg3 >= 0 && i._arg3 < p->_nliterals && sq_type(p->_literals[i._arg3]) == OT_STRING) ? i._arg3 : -1;
                }
            } else {
                for(SQInteger r = 0; r < p->_stacksize; ++r)
                    if(analysis.facts[ip].writes.test(r)) { cur_arr_ip[r] = -1; cur_str_lit[r] = -1; }
            }
        }
        // Empty NEWOBJ NOT_ARRAY defaults to local int array.
        for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
            if(p->_instructions[ip].op == _OP_NEWOBJ && p->_instructions[ip]._arg3 == NOT_ARRAY && newobj_kind[ip] == 0)
                newobj_kind[ip] = 2;
        }
    }

    auto merge_slot = [](StrSlotInfo a, StrSlotInfo b, bool &ok, bool cursor = false) -> StrSlotInfo {
        if(a.kind == VK_NONE) return b;
        if(b.kind == VK_NONE) return a;
        if(a == b) return a;
        if(a.kind == b.kind && (a.kind == VK_INT_ARR || a.kind == VK_INT_ARR_2D))
            return {a.kind, StrSlotInfo::joined_owner, -1};
        // Only find results and the VM's foreach cursor reserve -1 for null.
        // An arbitrary integer reaching this join could itself equal -1.
        if((a.kind == VK_OPT_INT && b.kind == VK_NULL) || (a.kind == VK_NULL && b.kind == VK_OPT_INT) ||
           (cursor && ((a.kind == VK_INT && (b.kind == VK_NULL || b.kind == VK_OPT_INT)) ||
                       (b.kind == VK_INT && (a.kind == VK_NULL || a.kind == VK_OPT_INT))))) {
            return {VK_OPT_INT, -1, -1};
        }
        ok = false;
        return a;
    };

    auto &state = plan.state;
    auto &call_method = plan.call_method;
    auto &call_lit_arr_id = plan.call_lit_arr_id;
    auto &call_sub_id = plan.call_sub_id;
    uint32_t &guard_mask = plan.guard_mask;
    SQObjectPtr &split_key = plan.split_key;
    SQObjectPtr &array_key = plan.array_key;
    bool &has_string_feature = plan.has_string_feature;
    bool &has_self_calls = plan.has_self_calls;

    // Allow up to 4 restarts if empty NOT_TABLE sites specialize to str->str (4) or str->iarr (5).
    for(unsigned spec_pass = 0; spec_pass < 4; ++spec_pass) {
    bool restart_spec = false;
    state.assign(p->_ninstructions, {});
    state[0].assign(p->_stacksize, StrSlotInfo{});
    for(SQInteger i = 1; i < p->_nparameters; ++i) {
        StrValKind pk = param_kinds[i] == PK_STR ? VK_STR :
                        param_kinds[i] == PK_CURSOR ? VK_CURSOR :
                        param_kinds[i] == PK_INT_ARR ? VK_INT_ARR : VK_INT;
        state[0][i] = {pk, param_kinds[i] == PK_CURSOR ? i : -1, -1};
    }

    call_method.assign(p->_ninstructions, SM_NONE);
    call_lit_arr_id.assign(p->_ninstructions, -1);
    call_sub_id.assign(p->_ninstructions, -1);
    guard_mask = 0;
    has_string_feature = false;
    has_self_calls = false;

    std::set<SQInteger> worklist{0};
    unsigned visits = 0;
    while(!worklist.empty()) {
        if(++visits > 32768) return false;
        SQInteger ip = *worklist.begin();
        worklist.erase(worklist.begin());
        const auto &in = state[ip];
        auto out = in;
        const auto &i = p->_instructions[ip];
        const auto &f = analysis.facts[ip];
        if(f.target >= p->_ninstructions || f.writes.test(0)) return false;

        auto lit_info = [&](SQInteger lit_idx) -> StrSlotInfo {
            if(lit_idx < 0 || lit_idx >= p->_nliterals) return {VK_NONE, -1, -1};
            SQObjectType t = sq_type(p->_literals[lit_idx]);
            if(t == OT_INTEGER || t == OT_BOOL) return {VK_INT, -1, -1};
            if(t == OT_STRING) return {VK_STR, -1, -1};
            if(t == OT_NULL) return {VK_NULL, -1, -1};
            return {VK_NONE, -1, -1};
        };

        auto is_int_like = [](StrValKind k) { return k == VK_INT || k == VK_OPT_INT; };
        // A copied index can merge with arbitrary integers, for example
        // in (pos == null ? text.len() : pos). Guard the copy on a miss.
        auto moved = [](StrSlotInfo value) {
            if(value.kind == VK_OPT_INT) value.kind = VK_INT;
            return value;
        };
        switch(i.op) {
        case _OP_LINE:
        case _OP_JMP:
            break;
        case _OP_LOADINT:
        case _OP_LOADBOOL:
            out[i._arg0] = {VK_INT, -1, -1};
            break;
        case _OP_CLOSURE: {
            if(i._arg2 != 255 || i._arg1 < 0 || i._arg1 >= p->_nfunctions ||
               sq_type(p->_functions[i._arg1]) != OT_FUNCPROTO) return false;
            SQFunctionProto *cp = _funcproto(p->_functions[i._arg1]);
            if(!cp || cp->_bgenerator || cp->_varparams || cp->_ndefaultparams || cp->_noutervalues) return false;
            out[i._arg0] = {VK_CLOSURE, i._arg1, -1};
            has_string_feature = true;
            break;
        }
        case _OP_LOADNULLS:
            for(SQInteger k = 0; k < i._arg1; ++k) out[i._arg0 + k] = {VK_NULL, -1, -1};
            break;
        case _OP_LOAD: {
            auto li = lit_info(i._arg1);
            if(li.kind == VK_NONE) return false;
            out[i._arg0] = li;
            break;
        }
        case _OP_DLOAD: {
            auto l1 = lit_info(i._arg1), l2 = lit_info(i._arg3);
            if(l1.kind == VK_NONE || l2.kind == VK_NONE) return false;
            out[i._arg0] = l1;
            out[i._arg2] = l2;
            break;
        }
        case _OP_MOVE:
            if(in[i._arg1].kind == VK_NONE || in[i._arg1].kind == VK_PREP) return false;
            out[i._arg0] = moved(in[i._arg1]);
            break;
        case _OP_DMOVE:
            if(in[i._arg1].kind == VK_NONE || in[i._arg1].kind == VK_PREP ||
               in[i._arg3].kind == VK_NONE || in[i._arg3].kind == VK_PREP) return false;
            out[i._arg0] = moved(in[i._arg1]);
            out[i._arg2] = (i._arg3 == i._arg0) ? out[i._arg0] : moved(in[i._arg3]);
            break;
        case _OP_NEWOBJ:
            if(newobj_kind[ip] == 1) {
                out[i._arg0] = {VK_LIT_ARR, newobj_to_arr[ip], -1};
            } else if(newobj_kind[ip] == 2) {
                // Disallow reinitializing a local int array slot while another live slot aliases it.
                for(SQInteger r = 0; r < p->_stacksize; ++r) {
                    if(r != i._arg0 && analysis.live_in[ip].test(r) &&
                       in[r].may_use_buffer(VK_INT_ARR, i._arg0)) return false;
                }
                out[i._arg0] = {VK_INT_ARR, i._arg0, -1};
            } else if(newobj_kind[ip] >= 3 && newobj_kind[ip] <= 5) {
                StrValKind tk = newobj_kind[ip] == 3 ? VK_STR_TBL : (newobj_kind[ip] == 4 ? VK_STR_STR_TBL : VK_STR_ARR_TBL);
                for(SQInteger r = 0; r < p->_stacksize; ++r) {
                    if(r != i._arg0 && analysis.live_in[ip].test(r) &&
                       (in[r].kind == VK_STR_TBL || in[r].kind == VK_STR_STR_TBL || in[r].kind == VK_STR_ARR_TBL) &&
                       in[r].aux == i._arg0) return false;
                }
                out[i._arg0] = {tk, i._arg0, ip};
            } else {
                return false;
            }
            has_string_feature = true;
            break;
        case _OP_APPENDARRAY:
            if(append_kind[ip] == 0) return false;
            if(append_kind[ip] == 2 && i._arg2 == AAT_STACK && !is_int_like(in[i._arg1].kind)) return false;
            break;
        case _OP_GET: {
            auto recv = in[i._arg1];
            auto idx = in[i._arg2];
            if(recv.kind == VK_STR_TBL || recv.kind == VK_STR_STR_TBL || recv.kind == VK_STR_ARR_TBL) {
                if(idx.kind != VK_STR) return false;
                if(recv.kind == VK_STR_TBL) out[i._arg0] = {VK_INT, -1, -1};
                else if(recv.kind == VK_STR_STR_TBL) out[i._arg0] = {VK_STR, -1, -1};
                else out[i._arg0] = {VK_INT_ARR, -1, -1};
                has_string_feature = true;
                break;
            }
            if(!is_int_like(idx.kind)) return false;
            if(recv.kind == VK_LIT_ARR || recv.kind == VK_STR_VEC) {
                out[i._arg0] = {VK_STR, -1, -1};
                has_string_feature = true;
            } else if(recv.kind == VK_INT_ARR_2D) {
                out[i._arg0] = {VK_INT_ARR, -1, -1};
                has_string_feature = true;
            } else if(recv.kind == VK_STR || recv.kind == VK_INT_ARR || recv.kind == VK_CURSOR) {
                out[i._arg0] = {VK_INT, -1, -1};
                has_string_feature = true;
            } else {
                return false;
            }
            break;
        }
        case _OP_GETK: {
            if(i._arg1 < 0 || i._arg1 >= p->_nliterals) return false;
            auto recv = in[i._arg2];
            if(recv.kind == VK_STR_TBL || recv.kind == VK_STR_STR_TBL || recv.kind == VK_STR_ARR_TBL) {
                if(sq_type(p->_literals[i._arg1]) != OT_STRING) return false;
                if(recv.kind == VK_STR_TBL) out[i._arg0] = {VK_INT, -1, -1};
                else if(recv.kind == VK_STR_STR_TBL) out[i._arg0] = {VK_STR, -1, -1};
                else out[i._arg0] = {VK_INT_ARR, -1, -1};
                has_string_feature = true;
                break;
            }
            if(sq_type(p->_literals[i._arg1]) != OT_INTEGER) return false;
            if(recv.kind == VK_LIT_ARR || recv.kind == VK_STR_VEC) {
                out[i._arg0] = {VK_STR, -1, -1};
                has_string_feature = true;
            } else if(recv.kind == VK_INT_ARR_2D) {
                out[i._arg0] = {VK_INT_ARR, -1, -1};
                has_string_feature = true;
            } else if(recv.kind == VK_STR || recv.kind == VK_INT_ARR || recv.kind == VK_CURSOR) {
                out[i._arg0] = {VK_INT, -1, -1};
                has_string_feature = true;
            } else {
                return false;
            }
            break;
        }
        case _OP_SET: {
            auto rk = in[i._arg1].kind;
            if(rk == VK_STR_TBL) {
                if(in[i._arg2].kind != VK_STR) return false;
                if(in[i._arg3].kind == VK_STR && in[i._arg1].sub_id >= 0 && newobj_kind[in[i._arg1].sub_id] == 3) {
                    newobj_kind[in[i._arg1].sub_id] = 4; restart_spec = true; break;
                }
                if(in[i._arg3].kind == VK_INT_ARR && in[i._arg1].sub_id >= 0 && newobj_kind[in[i._arg1].sub_id] == 3) {
                    newobj_kind[in[i._arg1].sub_id] = 5; restart_spec = true; break;
                }
                if(!is_int_like(in[i._arg3].kind)) return false;
                if(i._arg0 != 255) out[i._arg0] = {VK_INT, -1, -1};
                has_string_feature = true;
                break;
            }
            if(rk == VK_STR_STR_TBL) {
                if(in[i._arg2].kind != VK_STR || in[i._arg3].kind != VK_STR) return false;
                if(i._arg0 != 255) out[i._arg0] = {VK_STR, -1, -1};
                has_string_feature = true;
                break;
            }
            if(rk == VK_STR_ARR_TBL) {
                if(in[i._arg2].kind != VK_STR || in[i._arg3].kind != VK_INT_ARR) return false;
                if(i._arg0 != 255) out[i._arg0] = in[i._arg3];
                has_string_feature = true;
                break;
            }
            if(rk == VK_INT_ARR_2D) {
                if(!is_int_like(in[i._arg2].kind) || in[i._arg3].kind != VK_INT_ARR) return false;
                if(i._arg0 != 255) out[i._arg0] = in[i._arg3];
                has_string_feature = true;
                break;
            }
            if((rk != VK_INT_ARR && rk != VK_CURSOR) ||
               !is_int_like(in[i._arg2].kind) || !is_int_like(in[i._arg3].kind)) return false;
            if(i._arg0 != 255) out[i._arg0] = {VK_INT, -1, -1};
            has_string_feature = true;
            break;
        }
        case _OP_NEWSLOT: {
            auto rk = in[i._arg1].kind;
            if(in[i._arg2].kind != VK_STR) return false;
            if(rk == VK_STR_TBL) {
                if(in[i._arg3].kind == VK_STR && in[i._arg1].sub_id >= 0 && newobj_kind[in[i._arg1].sub_id] == 3) {
                    newobj_kind[in[i._arg1].sub_id] = 4; restart_spec = true; break;
                }
                if(in[i._arg3].kind == VK_INT_ARR && in[i._arg1].sub_id >= 0 && newobj_kind[in[i._arg1].sub_id] == 3) {
                    newobj_kind[in[i._arg1].sub_id] = 5; restart_spec = true; break;
                }
                if(!is_int_like(in[i._arg3].kind)) return false;
                if(i._arg0 != 255) out[i._arg0] = {VK_INT, -1, -1};
                has_string_feature = true;
                break;
            }
            if(rk == VK_STR_STR_TBL) {
                if(in[i._arg3].kind != VK_STR) return false;
                if(i._arg0 != 255) out[i._arg0] = {VK_STR, -1, -1};
                has_string_feature = true;
                break;
            }
            if(rk == VK_STR_ARR_TBL) {
                if(in[i._arg3].kind != VK_INT_ARR) return false;
                if(i._arg0 != 255) out[i._arg0] = in[i._arg3];
                has_string_feature = true;
                break;
            }
            return false;
        }
        case _OP_EXISTS: {
            auto rk = in[i._arg1].kind;
            if((rk != VK_STR_TBL && rk != VK_STR_STR_TBL && rk != VK_STR_ARR_TBL) || in[i._arg2].kind != VK_STR) return false;
            out[i._arg0] = {VK_INT, -1, -1};
            has_string_feature = true;
            break;
        }
        case _OP_DELETE: {
            if(in[i._arg1].kind != VK_STR_TBL || in[i._arg2].kind != VK_STR) return false;
            if(i._arg0 != 255) out[i._arg0] = {VK_INT, -1, -1};
            has_string_feature = true;
            break;
        }
        case _OP_COMPARITH: {
            SQInteger selfidx = (SQInteger)(((SQUnsignedInteger)i._arg1 & 0xFFFF0000u) >> 16);
            SQInteger validx = (SQInteger)(i._arg1 & 0x0000FFFFu);
            if(selfidx < 0 || selfidx >= p->_stacksize || validx < 0 || validx >= p->_stacksize) return false;
            if(in[selfidx].kind != VK_INT_ARR || !is_int_like(in[i._arg2].kind) || !is_int_like(in[validx].kind)) return false;
            if(i._arg3 != '+' && i._arg3 != '-' && i._arg3 != '*' && i._arg3 != '/' && i._arg3 != '%') return false;
            if(i._arg0 != 255) out[i._arg0] = {VK_INT, -1, -1};
            has_string_feature = true;
            break;
        }
        case _OP_ADD: {
            auto lhs = in[i._arg2], rhs = in[i._arg1];
            if(is_int_like(lhs.kind) && is_int_like(rhs.kind)) {
                out[i._arg0] = {VK_INT, -1, -1};
            } else if(lhs.kind == VK_STR && (rhs.kind == VK_STR || is_int_like(rhs.kind))) {
                out[i._arg0] = {VK_STR, -1, -1};
                has_string_feature = true;
            } else {
                return false;
            }
            break;
        }
        case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD: case _OP_BITW:
            if(!is_int_like(in[i._arg2].kind) || !is_int_like(in[i._arg1].kind)) return false;
            out[i._arg0] = {VK_INT, -1, -1};
            break;
        case _OP_NEG: case _OP_BWNOT: case _OP_NOT:
            if(!is_int_like(in[i._arg1].kind)) return false;
            out[i._arg0] = {VK_INT, -1, -1};
            break;
        case _OP_INCL: case _OP_PINCL:
            if(!is_int_like(in[i._arg1].kind)) return false;
            out[i._arg1] = {VK_INT, -1, -1};
            if(i.op == _OP_PINCL && i._arg0 != 255) out[i._arg0] = {VK_INT, -1, -1};
            break;
        case _OP_EQ: case _OP_NE: {
            auto lhs = in[i._arg2];
            auto rhs = i._arg3 ? lit_info(i._arg1) : in[i._arg1];
            bool ok_eq = (lhs.kind == VK_INT && rhs.kind == VK_INT) ||
                         (lhs.kind == VK_STR && rhs.kind == VK_STR) ||
                         ((lhs.kind == VK_OPT_INT || lhs.kind == VK_INT) && rhs.kind == VK_NULL) ||
                         (lhs.kind == VK_NULL && (rhs.kind == VK_OPT_INT || rhs.kind == VK_INT)) ||
                         (lhs.kind == VK_OPT_INT && (rhs.kind == VK_INT || rhs.kind == VK_OPT_INT));
            if(!ok_eq) return false;
            out[i._arg0] = {VK_INT, -1, -1};
            break;
        }
        case _OP_CMP:
            if(!is_int_like(in[i._arg2].kind) || !is_int_like(in[i._arg1].kind)) return false;
            out[i._arg0] = {VK_INT, -1, -1};
            break;
        case _OP_JCMP:
            if(!is_int_like(in[i._arg2].kind) || !is_int_like(in[i._arg0].kind)) return false;
            break;
        case _OP_JZ:
            if(in[i._arg0].kind != VK_INT && in[i._arg0].kind != VK_OPT_INT) return false;
            break;
        case _OP_AND: case _OP_OR:
            if(in[i._arg2].kind != VK_INT) return false;
            out[i._arg0] = {VK_INT, -1, -1};
            break;
        case _OP_PREPCALLK: {
            if(i._arg1 < 0 || i._arg1 >= p->_nliterals) return false;
            const SQObjectPtr &key = p->_literals[i._arg1];
            StrMethodKind mk = SM_NONE;
            SQInteger sub_id = -1;
            if(i._arg2 == 0) {
                if(lit_eq_str(key, "split")) {
                    mk = SM_ROOT_SPLIT;
                    guard_mask |= SG_ROOT_SPLIT;
                    split_key = key;
                } else if(lit_eq_str(key, "array")) {
                    mk = SM_ROOT_ARRAY;
                    guard_mask |= SG_ROOT_ARRAY;
                    array_key = key;
                } else if(allow_sub_calls && stack && sq_type(stack[0]) == OT_TABLE && sq_type(key) == OT_STRING) {
                    SQObjectPtr val;
                    if(!_table(stack[0])->GetRaw(key, val) || sq_type(val) != OT_CLOSURE) return false;
                    SQClosure *callee = _closure(val);
                    if(!callee || callee->_env || !callee->_function || (!is_sub_body && callee->_function == p) ||
                       callee->_function->_bgenerator || callee->_function->_varparams ||
                       callee->_function->_ndefaultparams || callee->_function->_noutervalues) return false;
                    for(SQInteger si = 0; si < (SQInteger)root_plan.sub_callees.size(); ++si) {
                        if(root_plan.sub_callees[si].closure == callee) { sub_id = si; break; }
                    }
                    if(sub_id < 0) {
                        if(root_plan.sub_callees.size() >= 12) return false;
                        sub_id = (SQInteger)root_plan.sub_callees.size();
                        LocalStringSubCallee sc;
                        sc.key = key;
                        sc.closure = callee;
                        root_plan.sub_callees.push_back(std::move(sc));
                    }
                    mk = SM_SUB_CALL;
                } else {
                    return false;
                }
            } else {
                auto recv = in[i._arg2];
                if(recv.kind == VK_STR) {
                    if(lit_eq_str(key, "len")) { mk = SM_STR_LEN; guard_mask |= SG_STR_LEN; }
                    else if(lit_eq_str(key, "find")) { mk = SM_STR_FIND; guard_mask |= SG_STR_FIND; }
                    else if(lit_eq_str(key, "slice")) { mk = SM_STR_SLICE; guard_mask |= SG_STR_SLICE; }
                    else if(lit_eq_str(key, "tolower")) { mk = SM_STR_TOLOWER; guard_mask |= SG_STR_TOLOWER; }
                    else if(lit_eq_str(key, "toupper")) { mk = SM_STR_TOUPPER; guard_mask |= SG_STR_TOUPPER; }
                    else return false;
                } else if(recv.kind == VK_INT) {
                    if(lit_eq_str(key, "tostring")) { mk = SM_INT_TOSTRING; guard_mask |= SG_INT_TOSTR; }
                    else return false;
                } else if(recv.kind == VK_STR_VEC || recv.kind == VK_LIT_ARR || recv.kind == VK_INT_ARR) {
                    if(lit_eq_str(key, "len")) { mk = SM_ARR_LEN; guard_mask |= SG_ARR_LEN; }
                    else if(recv.kind == VK_INT_ARR && lit_eq_str(key, "append")) { mk = SM_IARR_APPEND; guard_mask |= SG_ARR_APPEND; }
                    else if(recv.kind == VK_INT_ARR && lit_eq_str(key, "filter")) { mk = SM_IARR_FILTER; guard_mask |= SG_ARR_FILTER; }
                    else if(recv.kind == VK_INT_ARR && lit_eq_str(key, "map")) { mk = SM_IARR_MAP; guard_mask |= SG_ARR_MAP; }
                    else if(recv.kind == VK_INT_ARR && lit_eq_str(key, "reduce")) { mk = SM_IARR_REDUCE; guard_mask |= SG_ARR_REDUCE; }
                    else if(recv.kind != VK_INT_ARR && lit_eq_str(key, "join")) { mk = SM_ARR_JOIN; guard_mask |= SG_ARR_JOIN; }
                    else return false;
                } else if(recv.kind == VK_STR_TBL || recv.kind == VK_STR_STR_TBL || recv.kind == VK_STR_ARR_TBL) {
                    if(lit_eq_str(key, "len")) { mk = SM_TBL_LEN; guard_mask |= SG_TBL_LEN; }
                    else return false;
                } else {
                    return false;
                }
            }
            out[i._arg0] = {VK_PREP, (SQInteger)mk, sub_id};
            out[i._arg3] = (i._arg2 == 0) ? StrSlotInfo{VK_NULL, -1, -1} : in[i._arg2];
            has_string_feature = true;
            break;
        }
        case _OP_CALL: {
            if(in[i._arg1].kind != VK_PREP) return false;
            StrMethodKind mk = (StrMethodKind)in[i._arg1].aux;
            if(call_method[ip] != SM_NONE && call_method[ip] != mk) return false;
            call_method[ip] = mk;
            SQInteger base = i._arg2;
            SQInteger nargs = i._arg3;
            StrSlotInfo res{VK_INT, -1, -1};
            switch(mk) {
            case SM_STR_LEN:
                if(nargs != 1 || in[base].kind != VK_STR) return false;
                res = {VK_INT, -1, -1};
                break;
            case SM_STR_FIND:
                if((nargs != 2 && nargs != 3) || in[base].kind != VK_STR || in[base + 1].kind != VK_STR ||
                   (nargs == 3 && !is_int_like(in[base + 2].kind))) return false;
                res = {VK_OPT_INT, -1, -1};
                break;
            case SM_STR_SLICE:
                if((nargs != 2 && nargs != 3) || in[base].kind != VK_STR || !is_int_like(in[base + 1].kind) ||
                   (nargs == 3 && !is_int_like(in[base + 2].kind))) return false;
                res = {VK_STR, -1, -1};
                break;
            case SM_STR_TOLOWER:
            case SM_STR_TOUPPER:
                if(nargs != 1 || in[base].kind != VK_STR) return false;
                res = {VK_STR, -1, -1};
                break;
            case SM_INT_TOSTRING:
                if(nargs != 1 || in[base].kind != VK_INT) return false;
                res = {VK_STR, -1, -1};
                break;
            case SM_ARR_LEN:
                if(nargs != 1 || (in[base].kind != VK_STR_VEC && in[base].kind != VK_LIT_ARR && in[base].kind != VK_INT_ARR)) return false;
                if(in[base].kind == VK_LIT_ARR) call_lit_arr_id[ip] = in[base].aux;
                res = {VK_INT, -1, -1};
                break;
            case SM_ARR_JOIN:
                if((nargs != 1 && nargs != 2) || (in[base].kind != VK_STR_VEC && in[base].kind != VK_LIT_ARR) ||
                   (nargs == 2 && in[base + 1].kind != VK_STR)) return false;
                if(in[base].kind == VK_LIT_ARR) call_lit_arr_id[ip] = in[base].aux;
                res = {VK_STR, -1, -1};
                break;
            case SM_IARR_APPEND:
                if(nargs != 2 || in[base].kind != VK_INT_ARR || !is_int_like(in[base + 1].kind)) return false;
                res = {VK_INT, -1, -1};
                break;
            case SM_IARR_FILTER:
            case SM_IARR_MAP:
            case SM_IARR_REDUCE: {
                if(in[base].kind != VK_INT_ARR || in[base + 1].kind != VK_CLOSURE) return false;
                if(mk == SM_IARR_REDUCE) {
                    if(nargs != 2 && nargs != 3) return false;
                    if(nargs == 3 && !is_int_like(in[base + 2].kind)) return false;
                } else {
                    if(nargs != 2) return false;
                }
                SQInteger fidx = in[base + 1].aux;
                if(fidx < 0 || fidx >= p->_nfunctions || sq_type(p->_functions[fidx]) != OT_FUNCPROTO) return false;
                SQFunctionProto *cb_proto = _funcproto(p->_functions[fidx]);
                SQInteger want_params = (mk == SM_IARR_MAP) ? 2 : 3;
                if(cb_proto->_nparameters != want_params) return false;
                SQInteger sub_id = -1;
                for(SQInteger si = 0; si < (SQInteger)root_plan.sub_callees.size(); ++si) {
                    if(root_plan.sub_callees[si].local_proto == cb_proto) { sub_id = si; break; }
                }
                if(sub_id < 0) {
                    if(root_plan.sub_callees.size() >= 12) return false;
                    sub_id = (SQInteger)root_plan.sub_callees.size();
                    LocalStringSubCallee sc;
                    sc.local_proto = cb_proto;
                    root_plan.sub_callees.push_back(std::move(sc));
                }
                if(call_sub_id[ip] >= 0 && call_sub_id[ip] != sub_id) return false;
                call_sub_id[ip] = sub_id;
                std::vector<StrParamKind> cb_pks(want_params, PK_INT);
                if(!root_plan.sub_callees[sub_id].analyzed) {
                    root_plan.sub_callees[sub_id].analyzed = true;
                    root_plan.sub_callees[sub_id].plan.reset(new LocalStringPlan());
                    root_plan.sub_callees[sub_id].plan->param_kinds = cb_pks;
                    LocalStringPlan *cb_plan = root_plan.sub_callees[sub_id].plan.get();
                    if(!analyze_local_strings(cb_proto, stack, cb_pks, true, false, *cb_plan, &root_plan)) return false;
                    if(cb_plan->returns_void) return false;
                    root_plan.guard_mask |= cb_plan->guard_mask;
                } else if(root_plan.sub_callees[sub_id].plan->param_kinds != cb_pks) {
                    return false;
                }
                has_string_feature = true;
                if(mk == SM_IARR_REDUCE) {
                    res = {VK_INT, -1, -1};
                } else {
                    SQInteger dst_reg = (i._arg0 != 255) ? i._arg0 : base;
                    for(SQInteger r = 0; r < p->_stacksize; ++r) {
                        if(r != dst_reg && analysis.live_in[ip].test(r) &&
                           in[r].may_use_buffer(VK_INT_ARR, dst_reg)) return false;
                    }
                    res = {VK_INT_ARR, dst_reg, -1};
                }
                break;
            }
            case SM_TBL_LEN:
                if(nargs != 1 || (in[base].kind != VK_STR_TBL && in[base].kind != VK_STR_STR_TBL && in[base].kind != VK_STR_ARR_TBL)) return false;
                res = {VK_INT, -1, -1};
                break;
            case SM_ROOT_SPLIT:
                if((nargs != 3 && nargs != 4) || in[base + 1].kind != VK_STR || in[base + 2].kind != VK_STR ||
                   (nargs == 4 && in[base + 3].kind != VK_INT)) return false;
                res = {VK_STR_VEC, -1, -1};
                break;
            case SM_ROOT_ARRAY: {
                if((nargs != 2 && nargs != 3) || !is_int_like(in[base + 1].kind)) return false;
                SQInteger dst_reg = (i._arg0 != 255) ? i._arg0 : base;
                if(nargs == 3 && in[base + 2].kind == VK_NULL) {
                    for(SQInteger r = 0; r < p->_stacksize; ++r) {
                        if(r != dst_reg && analysis.live_in[ip].test(r) &&
                           in[r].may_use_buffer(VK_INT_ARR_2D, dst_reg)) return false;
                    }
                    res = {VK_INT_ARR_2D, dst_reg, -1};
                } else {
                    if(nargs == 3 && !is_int_like(in[base + 2].kind)) return false;
                    for(SQInteger r = 0; r < p->_stacksize; ++r) {
                        if(r != dst_reg && analysis.live_in[ip].test(r) &&
                           in[r].may_use_buffer(VK_INT_ARR, dst_reg)) return false;
                    }
                    res = {VK_INT_ARR, dst_reg, -1};
                }
                break;
            }
            case SM_SUB_CALL: {
                SQInteger sub_id = in[i._arg1].sub_id;
                if(sub_id < 0 || sub_id >= (SQInteger)root_plan.sub_callees.size()) return false;
                if(call_sub_id[ip] >= 0 && call_sub_id[ip] != sub_id) return false;
                call_sub_id[ip] = sub_id;
                SQClosure *sub_closure = root_plan.sub_callees[sub_id].closure;
                SQObjectPtr sub_key = root_plan.sub_callees[sub_id].key;
                if(nargs != sub_closure->_function->_nparameters) return false;
                std::vector<StrParamKind> sub_pks(nargs, PK_INT);
                for(SQInteger n = 1; n < nargs; ++n) {
                    auto ak = in[base + n].kind;
                    if(ak == VK_STR) sub_pks[n] = PK_STR;
                    else if(ak == VK_CURSOR) sub_pks[n] = PK_CURSOR;
                    else if(ak == VK_INT_ARR) sub_pks[n] = param_is_cursor_only(sub_closure->_function, n) ? PK_CURSOR : PK_INT_ARR;
                    else if(is_int_like(ak)) sub_pks[n] = PK_INT;
                    else return false;
                }
                if(!root_plan.sub_callees[sub_id].analyzed) {
                    root_plan.sub_callees[sub_id].analyzed = true;
                    root_plan.sub_callees[sub_id].plan.reset(new LocalStringPlan());
                    root_plan.sub_callees[sub_id].plan->param_kinds = sub_pks;
                    SQFunctionProto *sub_proto = sub_closure->_function;
                    SQObjectPtr sub_keepalive;
                    SQJitScalarInlinePlan sub_inline;
                    bool has_iarr_arg = false;
                    for(SQInteger n = 1; n < nargs; ++n) if(sub_pks[n] == PK_INT_ARR) has_iarr_arg = true;
                    if(!has_iarr_arg) {
                        SQObjectPtr sub_entry[SQJitLeafPlan::MAX_PARAMETERS];
                        sub_entry[0] = stack[0];
                        for(SQInteger n = 1; n < nargs; ++n) sub_entry[n] = (SQInteger)0;
                        if(sub_inline.Build(sub_proto, sub_entry, sub_closure)) {
                            sub_proto = sub_inline.Lowered();
                            sub_keepalive = SQObjectPtr(sub_proto);
                        }
                    }
                    LocalStringPlan *sub_plan_ptr = root_plan.sub_callees[sub_id].plan.get();
                    if(!analyze_local_strings(sub_proto, stack, sub_pks, true, false, *sub_plan_ptr, &root_plan)) return false;
                    sub_plan_ptr->proto_keepalive = sub_keepalive;
                    SQJitScalarBinding self_b;
                    self_b.key = sub_key;
                    self_b.target = SQObjectPtr(sub_closure->GetWeakRef(OT_CLOSURE));
                    append_unique_binding(root_plan.bindings, self_b);
                    for(const auto &ib : sub_inline.bindings) append_unique_binding(root_plan.bindings, ib);
                    if((sub_plan_ptr->guard_mask & SG_ROOT_SPLIT) && (root_plan.guard_mask & SG_ROOT_SPLIT) &&
                       _rawval(root_plan.split_key) != _rawval(sub_plan_ptr->split_key)) return false;
                    if((sub_plan_ptr->guard_mask & SG_ROOT_ARRAY) && (root_plan.guard_mask & SG_ROOT_ARRAY) &&
                       _rawval(root_plan.array_key) != _rawval(sub_plan_ptr->array_key)) return false;
                    if(sub_plan_ptr->guard_mask & SG_ROOT_SPLIT) root_plan.split_key = sub_plan_ptr->split_key;
                    if(sub_plan_ptr->guard_mask & SG_ROOT_ARRAY) root_plan.array_key = sub_plan_ptr->array_key;
                    root_plan.guard_mask |= sub_plan_ptr->guard_mask;
                } else if(root_plan.sub_callees[sub_id].plan->param_kinds != sub_pks) {
                    return false;
                }
                has_string_feature = true;
                res = {VK_INT, -1, -1};
                break;
            }
            default:
                return false;
            }
            if(i._arg0 != 255) out[i._arg0] = res;
            break;
        }
        case SQJIT_OP_SELF_CALL: {
            if(i._arg2 != p->_nparameters) return false;
            for(SQInteger n = 1; n < p->_nparameters; ++n) {
                auto ak = in[i._arg1 + n].kind;
                if(param_kinds[n] == PK_STR) { if(ak != VK_STR) return false; }
                else if(param_kinds[n] == PK_CURSOR) { if(ak != VK_CURSOR) return false; }
                else if(param_kinds[n] == PK_INT_ARR) { if(ak != VK_INT_ARR) return false; }
                else { if(!is_int_like(ak)) return false; }
            }
            has_self_calls = true;
            has_string_feature = true;
            if(i._arg0 != 255) out[i._arg0] = {VK_INT, -1, -1};
            break;
        }
        case _OP_POSTFOREACH:
            return false;
        case _OP_FOREACH: {
            auto ck = in[i._arg0].kind;
            auto ik = in[i._arg2 + 2].kind;
            if(ik != VK_NULL && ik != VK_INT && ik != VK_OPT_INT) return false;
            if(ck != VK_INT_ARR && ck != VK_LIT_ARR && ck != VK_STR_VEC && ck != VK_STR_TBL) return false;
            if(ip + 2 >= p->_ninstructions || p->_instructions[ip + 1].op != _OP_POSTFOREACH) return false;
            has_string_feature = true;
            auto exit_out = in;
            auto body_out = in;
            body_out[i._arg2 + 2] = {VK_INT, -1, -1};
            if(ck == VK_INT_ARR) {
                body_out[i._arg2] = {VK_INT, -1, -1};
                body_out[i._arg2 + 1] = {VK_INT, -1, -1};
            } else if(ck == VK_LIT_ARR || ck == VK_STR_VEC) {
                body_out[i._arg2] = {VK_INT, -1, -1};
                body_out[i._arg2 + 1] = {VK_STR, -1, -1};
            } else {
                body_out[i._arg2] = {VK_STR, -1, -1};
                body_out[i._arg2 + 1] = {VK_INT, -1, -1};
            }
            auto merge_state = [&](SQInteger dest, const std::vector<StrSlotInfo> &src) -> bool {
                if(dest < 0 || dest >= p->_ninstructions) return true;
                if(state[dest].empty()) {
                    state[dest].assign(p->_stacksize, StrSlotInfo{});
                    for(SQInteger r = 0; r < p->_stacksize; ++r) {
                        if(analysis.live_in[dest].test(r)) state[dest][r] = src[r];
                    }
                    worklist.insert(dest);
                    return true;
                }
                bool changed = false;
                for(SQInteger r = 0; r < p->_stacksize; ++r) {
                    if(!analysis.live_in[dest].test(r)) continue;
                    bool ok = true;
                    StrSlotInfo m = merge_slot(state[dest][r], src[r], ok);
                    if(!ok) return false;
                    if(m != state[dest][r]) { state[dest][r] = m; changed = true; }
                }
                if(changed) worklist.insert(dest);
                return true;
            };
            if(!merge_state(ip + 2, body_out)) return false;
            if(f.target >= 0 && !merge_state(f.target, exit_out)) return false;
            continue;
        }
        case _OP_RETURN:
            if(i._arg0 == 255) {
                bool targeted = false;
                for(SQInteger k = 0; k < p->_ninstructions; ++k) {
                    SQInteger t;
                    if(sq_bytecode_branch_target(p->_instructions[k], k, t) && t == ip) { targeted = true; break; }
                }
                if(ip > 0 && p->_instructions[ip - 1].op == _OP_RETURN && !targeted) break;
                if(is_sub_body) { plan.returns_void = true; break; }
                return false;
            }
            if(in[i._arg1].kind != VK_INT) return false;
            break;
        default:
            return false;
        }

        auto merge = [&](SQInteger dest) -> bool {
            if(dest < 0 || dest >= p->_ninstructions) return true;
            const auto &di = p->_instructions[dest];
            auto skip_reg = [&](SQInteger r) {
                return di.op == _OP_FOREACH && (r == di._arg2 || r == di._arg2 + 1);
            };
            if(state[dest].empty()) {
                state[dest].assign(p->_stacksize, StrSlotInfo{});
                for(SQInteger r = 0; r < p->_stacksize; ++r) {
                    if(analysis.live_in[dest].test(r) && !skip_reg(r)) state[dest][r] = out[r];
                }
                worklist.insert(dest);
                return true;
            }
            bool changed = false;
            for(SQInteger r = 0; r < p->_stacksize; ++r) {
                if(!analysis.live_in[dest].test(r) || skip_reg(r)) continue;
                bool ok = true;
                StrSlotInfo m = merge_slot(state[dest][r], out[r], ok,
                    di.op == _OP_FOREACH && r == di._arg2 + 2);
                if(!ok) return false;
                if(m != state[dest][r]) {
                    state[dest][r] = m;
                    changed = true;
                }
            }
            if(changed) worklist.insert(dest);
            return true;
        };
        if(restart_spec) break;
        if(f.fallthrough && !merge(ip + 1)) return false;
        if(f.target >= 0 && !merge(f.target)) return false;
    }
    if(!restart_spec) break;
    if(spec_pass == 3) return false;
    }

    if(require_feature && !has_string_feature) return false;

    // The private string map has a different hash and collision policy from
    // SQTable. Replay straight-line construction once to get VM foreach order.
    // The allocation site follows aliases in sub_id. Structural mutations
    // outside the initializer require the general backend. SET remains valid.
    plan.table_order.assign(p->_ninstructions, -1);
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        const auto &loop = p->_instructions[ip];
        if(loop.op != _OP_FOREACH || state[ip].empty()) continue;
        const auto &table = state[ip][loop._arg0];
        if(table.kind != VK_STR_TBL) continue;
        const SQInteger site = table.sub_id;
        if(site < 0 || site >= ip || newobj_kind[site] != 3) return false;
        if(plan.table_order[site] >= 0) continue;
        const auto &alloc = p->_instructions[site];
        if(alloc._arg1 < 0 || alloc._arg1 > 512) return false;
        SQObjectPtr shape = SQTable::Create(p->_sharedstate, alloc._arg1);
        SQInteger last = site;
        for(SQInteger n = 0; n < p->_ninstructions; ++n) {
            const auto &op = p->_instructions[n];
            if((op.op != _OP_NEWSLOT && op.op != _OP_DELETE) || state[n].empty()) continue;
            const auto &recv = state[n][op._arg1];
            if(recv.kind != VK_STR_TBL || recv.sub_id != site) continue;
            if(op.op == _OP_DELETE || n <= site || n >= ip || newslot_key[n] < 0) return false;
            _table(shape)->NewSlot(p->_literals[newslot_key[n]], SQObjectPtr());
            last = n;
        }
        for(SQInteger n = site + 1; n <= last; ++n) {
            const auto &f = analysis.facts[n];
            if(analysis.leaders[n] || !f.fallthrough || f.target >= 0 || f.writes.test(alloc._arg0)) return false;
        }
        plan.table_order[site] = (SQInteger)lit_arrays.size();
        lit_arrays.emplace_back();
        SQObjectPtr key, value;
        SQInteger cursor = 0;
        while((cursor = _table(shape)->Next(false, cursor, key, value)) != -1)
            lit_arrays.back().push_back({_string(key)->_val, _string(key)->_len});
    }

    // Determine which slots ever hold VK_STR, VK_STR_VEC, or VK_INT_ARR so we allocate only needed stack buffers.
    auto &slot_needs_str = plan.slot_needs_str;
    auto &slot_needs_vec = plan.slot_needs_vec;
    auto &slot_needs_iarr = plan.slot_needs_iarr;
    auto &slot_owns_iarr = plan.slot_owns_iarr;
    auto &slot_needs_arr2d = plan.slot_needs_arr2d;
    auto &slot_owns_arr2d = plan.slot_owns_arr2d;
    auto &slot_needs_tbl = plan.slot_needs_tbl;
    auto &slot_owns_tbl = plan.slot_owns_tbl;
    auto &slot_needs_int = plan.slot_needs_int;
    auto &slot_mutated_str = plan.slot_mutated_str;
    auto &slot_str_needs_buf = plan.slot_str_needs_buf;
    slot_needs_str.assign(p->_stacksize, false);
    slot_needs_vec.assign(p->_stacksize, false);
    slot_needs_iarr.assign(p->_stacksize, false);
    slot_owns_iarr.assign(p->_stacksize, false);
    slot_needs_arr2d.assign(p->_stacksize, false);
    slot_owns_arr2d.assign(p->_stacksize, false);
    slot_needs_tbl.assign(p->_stacksize, false);
    slot_owns_tbl.assign(p->_stacksize, false);
    slot_needs_int.assign(p->_stacksize, true);
    slot_mutated_str.assign(p->_stacksize, false);
    slot_str_needs_buf.assign(p->_stacksize, false);
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        if(state[ip].empty()) continue;
        for(SQInteger r = 0; r < p->_stacksize; ++r) {
            auto k = state[ip][r].kind;
            if(k == VK_STR) slot_needs_str[r] = true;
            else if(k == VK_STR_VEC) slot_needs_vec[r] = true;
            else if(k == VK_INT_ARR) slot_needs_iarr[r] = true;
            else if(k == VK_INT_ARR_2D) slot_needs_arr2d[r] = true;
            else if(k == VK_STR_TBL || k == VK_STR_STR_TBL || k == VK_STR_ARR_TBL) slot_needs_tbl[r] = true;
            else if(k == VK_INT || k == VK_OPT_INT) slot_needs_int[r] = true;
        }
        // Also check written destination slot of current instruction.
        const auto &i = p->_instructions[ip];
        if(i.op == _OP_NEWOBJ && newobj_kind[ip] == 2) {
            slot_needs_iarr[i._arg0] = true;
            slot_owns_iarr[i._arg0] = true;
        } else if(i.op == _OP_NEWOBJ && newobj_kind[ip] >= 3 && newobj_kind[ip] <= 5) {
            slot_needs_tbl[i._arg0] = true;
            slot_owns_tbl[i._arg0] = true;
        }
        if(i.op == _OP_ADD && state[ip][i._arg2].kind == VK_STR) {
            slot_needs_str[i._arg0] = true;
            slot_mutated_str[i._arg0] = true;
            slot_str_needs_buf[i._arg0] = true;
            slot_str_needs_buf[i._arg2] = true;
            if(state[ip][i._arg1].kind == VK_STR) slot_str_needs_buf[i._arg1] = true;
        }
        if((i.op == _OP_EQ || i.op == _OP_NE) && state[ip][i._arg2].kind == VK_STR) {
            slot_str_needs_buf[i._arg2] = true;
            if(!i._arg3) slot_str_needs_buf[i._arg1] = true;
        }
        if(i.op == _OP_CALL) {
            auto mk = call_method[ip];
            SQInteger base = i._arg2;
            SQInteger nargs = i._arg3;
            if(mk == SM_STR_FIND) {
                slot_str_needs_buf[base] = true;
                slot_str_needs_buf[base + 1] = true;
            } else if(mk == SM_STR_SLICE) {
                slot_str_needs_buf[base] = true;
                if(i._arg0 == 255) slot_mutated_str[base] = true;
            } else if(mk == SM_STR_TOLOWER || mk == SM_STR_TOUPPER) {
                slot_str_needs_buf[base] = true;
            } else if(mk == SM_ARR_JOIN && nargs == 2) {
                slot_str_needs_buf[base + 1] = true;
            } else if(mk == SM_ROOT_SPLIT) {
                slot_str_needs_buf[base + 1] = true;
                slot_str_needs_buf[base + 2] = true;
            } else if(mk == SM_IARR_FILTER || mk == SM_IARR_MAP) {
                SQInteger dst = (i._arg0 != 255) ? i._arg0 : base;
                slot_needs_iarr[dst] = true;
                slot_owns_iarr[dst] = true;
            } else if(mk == SM_ROOT_ARRAY) {
                SQInteger dst = (i._arg0 != 255) ? i._arg0 : base;
                if(nargs == 3 && state[ip][base + 2].kind == VK_NULL) {
                    slot_needs_arr2d[dst] = true;
                    slot_owns_arr2d[dst] = true;
                } else {
                    slot_needs_iarr[dst] = true;
                    slot_owns_iarr[dst] = true;
                }
            }
        }
        if(i.op == _OP_CALL && i._arg0 != 255) {
            auto mk = call_method[ip];
            if(mk == SM_STR_SLICE || mk == SM_STR_TOLOWER || mk == SM_STR_TOUPPER ||
               mk == SM_INT_TOSTRING || mk == SM_ARR_JOIN) {
                slot_needs_str[i._arg0] = true;
                slot_mutated_str[i._arg0] = true;
                slot_str_needs_buf[i._arg0] = true;
            } else if(mk == SM_ROOT_SPLIT) slot_needs_vec[i._arg0] = true;
            else if(mk == SM_IARR_FILTER || mk == SM_IARR_MAP) { slot_needs_iarr[i._arg0] = true; slot_owns_iarr[i._arg0] = true; }
            else if(mk == SM_ROOT_ARRAY) {
                if(i._arg3 == 3 && state[ip][i._arg2 + 2].kind == VK_NULL) {
                    slot_needs_arr2d[i._arg0] = true; slot_owns_arr2d[i._arg0] = true;
                } else {
                    slot_needs_iarr[i._arg0] = true; slot_owns_iarr[i._arg0] = true;
                }
            }
            else slot_needs_int[i._arg0] = true;
        }
        if((i.op == _OP_GET || i.op == _OP_GETK) && i._arg0 != 255) {
            auto rk = state[ip][i.op == _OP_GETK ? i._arg2 : i._arg1].kind;
            if(rk == VK_LIT_ARR || rk == VK_STR_VEC || rk == VK_STR_STR_TBL) slot_needs_str[i._arg0] = true;
            else if(rk == VK_STR_ARR_TBL || rk == VK_INT_ARR_2D) slot_needs_iarr[i._arg0] = true;
            else slot_needs_int[i._arg0] = true;
        }
        if(i.op == _OP_LOAD || i.op == _OP_DLOAD) {
            if(sq_type(p->_literals[i._arg1]) == OT_STRING) slot_needs_str[i._arg0] = true;
            else slot_needs_int[i._arg0] = true;
            if(i.op == _OP_DLOAD) {
                if(sq_type(p->_literals[i._arg3]) == OT_STRING) slot_needs_str[i._arg2] = true;
                else slot_needs_int[i._arg2] = true;
            }
        }
        if(i.op == _OP_MOVE || i.op == _OP_DMOVE) {
            auto k1 = state[ip][i._arg1].kind;
            if(k1 == VK_STR) slot_needs_str[i._arg0] = true;
            else if(k1 == VK_STR_VEC) slot_needs_vec[i._arg0] = true;
            else if(k1 == VK_INT_ARR) slot_needs_iarr[i._arg0] = true;
            else if(k1 == VK_INT_ARR_2D) slot_needs_arr2d[i._arg0] = true;
            else if(k1 == VK_STR_TBL || k1 == VK_STR_STR_TBL || k1 == VK_STR_ARR_TBL) slot_needs_tbl[i._arg0] = true;
            else slot_needs_int[i._arg0] = true;
            if(i.op == _OP_DMOVE) {
                auto k2 = (i._arg3 == i._arg0) ? k1 : state[ip][i._arg3].kind;
                if(k2 == VK_STR) slot_needs_str[i._arg2] = true;
                else if(k2 == VK_STR_VEC) slot_needs_vec[i._arg2] = true;
                else if(k2 == VK_INT_ARR) slot_needs_iarr[i._arg2] = true;
                else if(k2 == VK_INT_ARR_2D) slot_needs_arr2d[i._arg2] = true;
                else if(k2 == VK_STR_TBL || k2 == VK_STR_STR_TBL || k2 == VK_STR_ARR_TBL) slot_needs_tbl[i._arg2] = true;
                else slot_needs_int[i._arg2] = true;
            }
        }
        if(i.op == _OP_FOREACH) {
            auto ck = state[ip][i._arg0].kind;
            slot_needs_int[i._arg2 + 2] = true;
            if(ck == VK_STR_TBL) { slot_needs_str[i._arg2] = true; slot_needs_int[i._arg2 + 1] = true; }
            else if(ck == VK_LIT_ARR || ck == VK_STR_VEC) { slot_needs_int[i._arg2] = true; slot_needs_str[i._arg2 + 1] = true; }
            else { slot_needs_int[i._arg2] = true; slot_needs_int[i._arg2 + 1] = true; }
        }
        if(i.op == _OP_PREPCALLK && i._arg2 != 0) {
            auto rk = state[ip][i._arg2].kind;
            if(rk == VK_STR) slot_needs_str[i._arg3] = true;
            else if(rk == VK_STR_VEC) slot_needs_vec[i._arg3] = true;
            else if(rk == VK_INT_ARR) slot_needs_iarr[i._arg3] = true;
            else if(rk == VK_INT_ARR_2D) slot_needs_arr2d[i._arg3] = true;
            else if(rk == VK_STR_TBL || rk == VK_STR_STR_TBL || rk == VK_STR_ARR_TBL) slot_needs_tbl[i._arg3] = true;
            else if(rk == VK_INT) slot_needs_int[i._arg3] = true;
        }
    }
    // Propagate string-buffer ownership transitively through moves and PREPCALLK.
    for(bool changed = true; changed; ) {
        changed = false;
        for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
            if(state[ip].empty()) continue;
            const auto &i = p->_instructions[ip];
            auto prop = [&](SQInteger dst, SQInteger src) {
                if(slot_mutated_str[src] && !slot_mutated_str[dst]) {
                    slot_mutated_str[dst] = true;
                    changed = true;
                }
            };
            if(i.op == _OP_MOVE && state[ip][i._arg1].kind == VK_STR) prop(i._arg0, i._arg1);
            else if(i.op == _OP_DMOVE) {
                if(state[ip][i._arg1].kind == VK_STR) prop(i._arg0, i._arg1);
                SQInteger s2 = (i._arg3 == i._arg0) ? i._arg1 : i._arg3;
                if(state[ip][s2].kind == VK_STR) prop(i._arg2, s2);
            } else if(i.op == _OP_PREPCALLK && i._arg2 != 0 && state[ip][i._arg2].kind == VK_STR) {
                prop(i._arg3, i._arg2);
            }
        }
    }

    for(SQInteger r = 0; r < p->_stacksize; ++r) {
        if(slot_mutated_str[r]) slot_str_needs_buf[r] = true;
        if(slot_str_needs_buf[r]) slot_needs_str[r] = true;
    }
    return true;
}

static bool compile_local_strings(SQFunctionProto *p, SQObjectPtr *stack, SQClosure *closure,
                                  const std::vector<SQJitScalarBinding> &inlined_bindings,
                                  SQJitNative *native, SQJitCompileAttempt &attempt) {
    if(!p || !stack || !closure || closure->_env || !native ||
       p->_bgenerator || p->_varparams || p->_ndefaultparams || p->_noutervalues ||
       p->_ninstructions <= 0 || p->_ninstructions > 512 || p->_stacksize <= 0 ||
       p->_stacksize > 192 || p->_nparameters < 1 || p->_nparameters > SQJitLeafPlan::MAX_PARAMETERS ||
       p->_nparameters > p->_stacksize) {
        return false;
    }
    // Check arguments are int/bool/string/1-element int array cursor.
    std::vector<StrParamKind> param_kinds(p->_nparameters, PK_INT);
    for(SQInteger i = 1; i < p->_nparameters; ++i) {
        SQObjectType t = sq_type(stack[i]);
        if(t == OT_INTEGER) param_kinds[i] = PK_INT;
        else if(t == OT_BOOL) param_kinds[i] = PK_BOOL;
        else if(t == OT_STRING) param_kinds[i] = PK_STR;
        else if(t == OT_ARRAY && _array(stack[i])->Size() == 1 && sq_type(_array(stack[i])->_values[0]) == OT_INTEGER)
            param_kinds[i] = PK_CURSOR;
        else return false;
    }

    LocalStringPlan plan;
    if(!analyze_local_strings(p, stack, param_kinds, true, true, plan)) return false;
    auto check_void_calls = [&](const LocalStringPlan &bp) -> bool {
        for(SQInteger ip = 0; ip < bp.proto->_ninstructions; ++ip) {
            if(bp.call_method[ip] == SM_SUB_CALL && bp.call_sub_id[ip] >= 0) {
                const auto &sub = plan.sub_callees[bp.call_sub_id[ip]];
                if(sub.plan && sub.plan->returns_void && bp.proto->_instructions[ip]._arg0 != 255) return false;
            }
        }
        return true;
    };
    if(!check_void_calls(plan)) return false;
    for(const auto &sub : plan.sub_callees) {
        if(sub.analyzed && sub.plan && !check_void_calls(*sub.plan)) return false;
    }

    std::unique_ptr<StrArtifact> artifact(new StrArtifact());
    LLVMErrorRef jit_err = LLVMErrorSuccess;
    artifact->shared_jit = sqgi_llvm::get_or_create_shared_jit(sqjit_context(p->_sharedstate), &jit_err);
    checked(jit_err);
    if(!artifact->shared_jit || !artifact->shared_jit->jit) {
        return attempt.Reject(-1, SQ_JIT_REJECT_RESOURCE, "LLVM JIT unavailable");
    }
    auto pin_proto_strings = [&](SQFunctionProto *fp) {
        for(SQInteger li = 0; li < fp->_nliterals; ++li) {
            if(sq_type(fp->_literals[li]) == OT_STRING) {
                artifact->pinned_strings.push_back(fp->_literals[li]);
            }
        }
    };
    pin_proto_strings(p);
    artifact->bindings = inlined_bindings;
    for(const auto &b : plan.bindings) append_unique_binding(artifact->bindings, b);
    artifact->lit_arrays = std::move(plan.lit_arrays);
    for(auto &sub : plan.sub_callees) {
        if(!sub.analyzed) continue;
        pin_proto_strings(sub.plan->proto);
        sub.lit_array_offset = (SQInteger)artifact->lit_arrays.size();
        for(auto &la : sub.plan->lit_arrays) artifact->lit_arrays.push_back(std::move(la));
    }
    artifact->split_key = plan.split_key;
    artifact->array_key = plan.array_key;
    artifact->guard_mask = plan.guard_mask;

    // Verify guards hold right now before spending time compiling.
    if(!str_guards_ok(artifact.get(), p->_sharedstate, stack, closure)) return false;

    auto jit = artifact->shared_jit->jit;
    struct IrGuard {
        LLVMOrcThreadSafeContextRef thread = nullptr;
        LLVMModuleRef module = nullptr;
        LLVMBuilderRef builder = nullptr;
        ~IrGuard() {
            if(builder) LLVMDisposeBuilder(builder);
            if(module) LLVMDisposeModule(module);
            if(thread) LLVMOrcDisposeThreadSafeContext(thread);
        }
    } ir;
    ir.thread = LLVMOrcCreateNewThreadSafeContext();
    LLVMContextRef c = LLVMOrcThreadSafeContextGetContext(ir.thread);
    ir.module = LLVMModuleCreateWithNameInContext("sqjit_strings", c);
    LLVMSetTarget(ir.module, LLVMOrcLLJITGetTripleString(jit));
    LLVMSetDataLayout(ir.module, LLVMOrcLLJITGetDataLayoutStr(jit));
    ir.builder = LLVMCreateBuilderInContext(c);
    LLVMBuilderRef b = ir.builder;

    LLVMTypeRef word = LLVMInt64TypeInContext(c);
    LLVMTypeRef byte = LLVMInt8TypeInContext(c);
    LLVMTypeRef pointer = LLVMPointerTypeInContext(c, 0);
    LLVMTypeRef void_ty = LLVMVoidTypeInContext(c);
    LLVMTypeRef strbuf_ty = LLVMArrayType(byte, sizeof(SQJitStrBuf));
    LLVMTypeRef strvec_ty = LLVMArrayType(byte, sizeof(SQJitStrVec));
    LLVMTypeRef numvec_ty = LLVMArrayType(byte, sizeof(NumericVector));
    LLVMTypeRef arr2d_ty = LLVMArrayType(byte, sizeof(SQJitIntArr2D));
    LLVMTypeRef strtbl_ty = LLVMArrayType(byte, sizeof(SQJitStrIntTable));

    auto integer = [&](int64_t v) { return LLVMConstInt(word, (uint64_t)v, true); };
    auto ptr_const = [&](uintptr_t addr) { return LLVMConstIntToPtr(integer((int64_t)addr), pointer); };
    auto helper = [&](uintptr_t addr, LLVMTypeRef ret, const std::vector<LLVMValueRef> &args) {
        std::vector<LLVMTypeRef> types;
        for(auto a : args) types.push_back(LLVMTypeOf(a));
        auto fty = LLVMFunctionType(ret, types.data(), (unsigned)types.size(), false);
        std::vector<LLVMValueRef> vals = args;
        return LLVMBuildCall2(b, fty, ptr_const(addr), vals.data(), (unsigned)vals.size(), ret == void_ty ? "" : "call");
    };
    auto gep_bytes = [&](LLVMValueRef base, size_t off) {
        LLVMValueRef idx = integer((int64_t)off);
        return LLVMBuildInBoundsGEP2(b, byte, base, &idx, 1, "gep");
    };

    std::string entry_name = artifact->shared_jit->unique_symbol("sqjit_str");
    LLVMTypeRef params[] = {pointer, pointer, pointer};
    LLVMValueRef fn = LLVMAddFunction(ir.module, entry_name.c_str(), LLVMFunctionType(word, params, 3, false));
    LLVMBasicBlockRef outer_entry_bb = LLVMAppendBasicBlockInContext(c, fn, "entry");
    LLVMBasicBlockRef outer_fail_bb = LLVMAppendBasicBlockInContext(c, fn, "outer_guard_fail");

    auto make_body_sig = [&](const LocalStringPlan &bp, const std::string &name,
                             LLVMTypeRef &out_type, LLVMValueRef &out_fn,
                             std::vector<unsigned> &out_param_index) {
        out_param_index.assign(bp.proto->_nparameters, 0);
        std::vector<LLVMTypeRef> sp = {word, pointer};
        for(SQInteger idx = 1; idx < bp.proto->_nparameters; ++idx) {
            out_param_index[idx] = (unsigned)sp.size();
            if(bp.param_kinds[idx] == PK_STR) {
                sp.push_back(pointer);
                sp.push_back(word);
            } else if(bp.param_kinds[idx] == PK_CURSOR || bp.param_kinds[idx] == PK_INT_ARR) {
                sp.push_back(pointer);
            } else {
                sp.push_back(word);
            }
        }
        out_type = LLVMFunctionType(word, sp.data(), (unsigned)sp.size(), false);
        out_fn = LLVMAddFunction(ir.module, name.c_str(), out_type);
        LLVMSetLinkage(out_fn, LLVMInternalLinkage);
    };

    // Declare any analyzed sub-callees as internal functions in the same LLVM module.
    for(size_t si = 0; si < plan.sub_callees.size(); ++si) {
        auto &sub = plan.sub_callees[si];
        if(!sub.analyzed) continue;
        make_body_sig(*sub.plan, entry_name + "_sub" + std::to_string(si),
                      sub.fn_type, sub.fn_val, sub.param_index);
    }

    // If self-recursive, compile top-level body into internal self_fn(depth, ok_ptr, params...).
    // Pass PK_STR parameters by value as (ptr, len) so read-only strings stay in registers.
    LLVMTypeRef self_type = nullptr;
    LLVMValueRef self_fn = nullptr;
    std::vector<unsigned> self_param_index;
    if(plan.has_self_calls) {
        make_body_sig(plan, entry_name + "_body", self_type, self_fn, self_param_index);
    }

    // Outer entry: guard checks + parameter extraction.
    LLVMPositionBuilderAtEnd(b, outer_entry_bb);
    LLVMBasicBlockRef last_outer_bb = outer_entry_bb;
    auto outer_guard = [&](LLVMValueRef cond) {
        LLVMBasicBlockRef cont = LLVMAppendBasicBlockInContext(c, fn, "o_ok");
        LLVMBuildCondBr(b, cond, cont, outer_fail_bb);
        LLVMPositionBuilderAtEnd(b, cont);
        last_outer_bb = cont;
    };
    {
        LLVMValueRef ok = helper((uintptr_t)&str_guards_ok, word, {
            ptr_const((uintptr_t)artifact.get()),
            ptr_const((uintptr_t)p->_sharedstate),
            LLVMGetParam(fn, 0),
            LLVMGetParam(fn, 2)
        });
        outer_guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "guards_ok"));
    }

    // Extract parameters in outer fn.
    LLVMTypeRef type_ty = LLVMIntTypeInContext(c, sizeof(SQObjectType) * 8);
    std::vector<LLVMValueRef> outer_param_vals(p->_nparameters, nullptr);
    std::vector<LLVMValueRef> outer_cursor_allocas(p->_nparameters, nullptr);
    std::vector<LLVMValueRef> outer_str_ptrs(p->_nparameters, nullptr);
    std::vector<LLVMValueRef> outer_str_lens(p->_nparameters, nullptr);
    for(SQInteger idx = 1; idx < p->_nparameters; ++idx) {
        LLVMValueRef cell = gep_bytes(LLVMGetParam(fn, 0), (size_t)idx * sizeof(SQObjectPtr));
        if(param_kinds[idx] == PK_STR) {
            LLVMValueRef sp_ptr = LLVMBuildAlloca(b, pointer, "sp_ptr");
            LLVMValueRef sp_len = LLVMBuildAlloca(b, word, "sp_len");
            LLVMValueRef ok = helper((uintptr_t)&read_string_param, word, {LLVMGetParam(fn, 0), integer(idx), sp_ptr, sp_len});
            outer_guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "str_param_ok"));
            outer_str_ptrs[idx] = LLVMBuildLoad2(b, pointer, sp_ptr, "p");
            outer_str_lens[idx] = LLVMBuildLoad2(b, word, sp_len, "l");
        } else if(param_kinds[idx] == PK_CURSOR) {
            LLVMValueRef cv = LLVMBuildAlloca(b, word, "p_cur");
            LLVMValueRef ok = helper((uintptr_t)&read_cursor_param, word, {LLVMGetParam(fn, 0), integer(idx), cv});
            outer_guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "cur_param_ok"));
            outer_cursor_allocas[idx] = cv;
            outer_param_vals[idx] = cv;
        } else {
            SQObjectType expected = param_kinds[idx] == PK_BOOL ? OT_BOOL : OT_INTEGER;
            LLVMValueRef got_ty = LLVMBuildLoad2(b, type_ty, gep_bytes(cell, offsetof(SQObjectPtr, _type)), "arg_ty");
            outer_guard(LLVMBuildICmp(b, LLVMIntEQ, got_ty, LLVMConstInt(type_ty, (uint64_t)expected, false), "arg_ty_ok"));
            outer_param_vals[idx] = LLVMBuildLoad2(b, word, gep_bytes(cell, offsetof(SQObjectPtr, _unVal)), "arg_val");
        }
    }

    if(plan.has_self_calls) {
        LLVMValueRef ok_flag = LLVMBuildAlloca(b, byte, "self_ok");
        LLVMBuildStore(b, LLVMConstInt(byte, 1, false), ok_flag);
        std::vector<LLVMValueRef> call_args = {integer(0), ok_flag};
        for(SQInteger idx = 1; idx < p->_nparameters; ++idx) {
            if(param_kinds[idx] == PK_STR) {
                call_args.push_back(outer_str_ptrs[idx]);
                call_args.push_back(outer_str_lens[idx]);
            } else {
                call_args.push_back(outer_param_vals[idx]);
            }
        }
        LLVMValueRef res = LLVMBuildCall2(b, self_type, self_fn, call_args.data(), (unsigned)call_args.size(), "self_res");
        LLVMValueRef ok_v = LLVMBuildLoad2(b, byte, ok_flag, "ok_v");
        outer_guard(LLVMBuildICmp(b, LLVMIntNE, ok_v, LLVMConstInt(byte, 0, false), "body_ok"));
        for(SQInteger idx = 1; idx < p->_nparameters; ++idx) {
            if(outer_cursor_allocas[idx]) {
                helper((uintptr_t)&write_cursor_param, void_ty, {LLVMGetParam(fn, 0), integer(idx), LLVMBuildLoad2(b, word, outer_cursor_allocas[idx], "cv_out")});
            }
        }
        LLVMTypeRef pub_types[] = {pointer, word, word, pointer, word};
        auto pub_ty = LLVMFunctionType(word, pub_types, 5, false);
        LLVMValueRef pub_args[] = {
            LLVMGetParam(fn, 1), res, integer(SQ_JIT_SLOT_INT),
            ptr_const((uintptr_t)&sqjit_context(p->_sharedstate)), integer(0)
        };
        LLVMBuildRet(b, LLVMBuildCall2(b, pub_ty, ptr_const((uintptr_t)&publish), pub_args, 5, "publish"));
    }

    LLVMPositionBuilderAtEnd(b, outer_fail_bb);
    LLVMBuildRet(b, integer(SQ_JIT_NATIVE_GUARD_FAILED));

    static const char empty_str_lit[] = "";
    auto emit_body = [&](const LocalStringPlan &bp, LLVMValueRef active_fn, bool is_internal_body,
                         LLVMTypeRef body_self_type, LLVMValueRef body_self_fn,
                         const std::vector<unsigned> &body_param_index,
                         SQInteger lit_array_offset,
                         LLVMBasicBlockRef entry_insert_bb) -> bool {
        SQFunctionProto *fp = bp.proto;
        LLVMBasicBlockRef body_entry_bb = is_internal_body
            ? LLVMAppendBasicBlockInContext(c, active_fn, "body_entry")
            : entry_insert_bb;
        LLVMBasicBlockRef cleanup_fail_bb = LLVMAppendBasicBlockInContext(c, active_fn, "guard_fail");
        std::vector<LLVMBasicBlockRef> blocks(fp->_ninstructions);
        for(SQInteger ip = 0; ip < fp->_ninstructions; ++ip) {
            blocks[ip] = LLVMAppendBasicBlockInContext(c, active_fn, ("ip_" + std::to_string(ip)).c_str());
        }

        LLVMBuilderRef ab = nullptr;
        if(!is_internal_body) {
            ab = LLVMCreateBuilderInContext(c);
            LLVMValueRef first_inst = LLVMGetFirstInstruction(outer_entry_bb);
            if(first_inst) LLVMPositionBuilderBefore(ab, first_inst);
            else LLVMPositionBuilderAtEnd(ab, outer_entry_bb);
        }
        auto make_alloca = [&](LLVMTypeRef ty, const char *name) -> LLVMValueRef {
            return LLVMBuildAlloca(ab ? ab : b, ty, name);
        };

        LLVMPositionBuilderAtEnd(b, body_entry_bb);
        auto emit_str_init = [&](LLVMValueRef buf) {
            LLVMBuildStore(b, ptr_const((uintptr_t)empty_str_lit), gep_bytes(buf, offsetof(SQJitStrBuf, ptr)));
            LLVMBuildStore(b, integer(0), gep_bytes(buf, offsetof(SQJitStrBuf, len)));
            LLVMBuildStore(b, LLVMConstNull(pointer), gep_bytes(buf, offsetof(SQJitStrBuf, heap_buf)));
            LLVMBuildStore(b, integer(0), gep_bytes(buf, offsetof(SQJitStrBuf, heap_cap)));
        };

        std::vector<LLVMValueRef> int_slots(fp->_stacksize, nullptr);
        std::vector<LLVMValueRef> str_slots(fp->_stacksize, nullptr);
        std::vector<LLVMValueRef> str_ptr_slots(fp->_stacksize, nullptr);
        std::vector<LLVMValueRef> str_len_slots(fp->_stacksize, nullptr);
        std::vector<LLVMValueRef> vec_slots(fp->_stacksize, nullptr);
        std::vector<LLVMValueRef> iarr_slots(fp->_stacksize, nullptr);
        std::vector<LLVMValueRef> iarr_ptr_slots(fp->_stacksize, nullptr);
        std::vector<LLVMValueRef> arr2d_slots(fp->_stacksize, nullptr);
        std::vector<LLVMValueRef> arr2d_ptr_slots(fp->_stacksize, nullptr);
        std::vector<LLVMValueRef> tbl_slots(fp->_stacksize, nullptr);
        std::vector<LLVMValueRef> tbl_ptr_slots(fp->_stacksize, nullptr);
        std::vector<LLVMValueRef> cursor_slots(fp->_stacksize, nullptr);
        bool any_tbl = false;
        for(SQInteger r = 0; r < fp->_stacksize; ++r) {
            if(bp.slot_needs_int[r]) {
                int_slots[r] = make_alloca(word, ("i" + std::to_string(r)).c_str());
                LLVMBuildStore(b, integer(0), int_slots[r]);
            }
            if(bp.slot_str_needs_buf[r]) {
                str_slots[r] = make_alloca(strbuf_ty, ("s" + std::to_string(r)).c_str());
                emit_str_init(str_slots[r]);
            } else if(bp.slot_needs_str[r]) {
                str_ptr_slots[r] = make_alloca(pointer, ("sp" + std::to_string(r)).c_str());
                str_len_slots[r] = make_alloca(word, ("sl" + std::to_string(r)).c_str());
                LLVMBuildStore(b, ptr_const((uintptr_t)empty_str_lit), str_ptr_slots[r]);
                LLVMBuildStore(b, integer(0), str_len_slots[r]);
            }
            if(bp.slot_needs_vec[r]) {
                vec_slots[r] = make_alloca(strvec_ty, ("v" + std::to_string(r)).c_str());
                helper((uintptr_t)&strvec_init, void_ty, {vec_slots[r]});
            }
            if(bp.slot_owns_iarr[r]) {
                iarr_slots[r] = make_alloca(numvec_ty, ("a" + std::to_string(r)).c_str());
                helper((uintptr_t)&vector_init, void_ty, {iarr_slots[r]});
            }
            if(bp.slot_needs_iarr[r]) {
                iarr_ptr_slots[r] = make_alloca(pointer, ("ap" + std::to_string(r)).c_str());
                if(iarr_slots[r]) LLVMBuildStore(b, iarr_slots[r], iarr_ptr_slots[r]);
            }
            if(bp.slot_owns_arr2d[r]) {
                arr2d_slots[r] = make_alloca(arr2d_ty, ("a2d" + std::to_string(r)).c_str());
                helper((uintptr_t)&arr2d_init, void_ty, {arr2d_slots[r]});
            }
            if(bp.slot_needs_arr2d[r]) {
                arr2d_ptr_slots[r] = make_alloca(pointer, ("a2dp" + std::to_string(r)).c_str());
                if(arr2d_slots[r]) LLVMBuildStore(b, arr2d_slots[r], arr2d_ptr_slots[r]);
            }
            if(bp.slot_owns_tbl[r]) {
                tbl_slots[r] = make_alloca(strtbl_ty, ("t" + std::to_string(r)).c_str());
                LLVMSetAlignment(tbl_slots[r], alignof(SQJitStrIntTable));
                helper((uintptr_t)&strtbl_init, void_ty, {tbl_slots[r]});
                any_tbl = true;
            }
            if(bp.slot_needs_tbl[r]) {
                tbl_ptr_slots[r] = make_alloca(pointer, ("tp" + std::to_string(r)).c_str());
                if(tbl_slots[r]) LLVMBuildStore(b, tbl_slots[r], tbl_ptr_slots[r]);
                any_tbl = true;
            }
            cursor_slots[r] = make_alloca(pointer, ("c" + std::to_string(r)).c_str());
        }
        LLVMValueRef tbl_out_tmp = any_tbl ? make_alloca(word, "tbl_out") : nullptr;
        LLVMValueRef tbl_kptr_tmp = any_tbl ? make_alloca(pointer, "tbl_kptr") : nullptr;
        LLVMValueRef tbl_klen_tmp = any_tbl ? make_alloca(word, "tbl_klen") : nullptr;
        LLVMValueRef sub_ok_flag = nullptr;
        if(!is_internal_body && !plan.sub_callees.empty()) {
            sub_ok_flag = make_alloca(byte, "sub_ok_flag");
        }
        LLVMValueRef comma_sep_slot = nullptr;
        if(bp.guard_mask & SG_ARR_JOIN) {
            comma_sep_slot = make_alloca(strbuf_ty, "comma_sep");
            static const char comma_lit[] = ",";
            LLVMBuildStore(b, ptr_const((uintptr_t)comma_lit), gep_bytes(comma_sep_slot, offsetof(SQJitStrBuf, ptr)));
            LLVMBuildStore(b, integer(1), gep_bytes(comma_sep_slot, offsetof(SQJitStrBuf, len)));
            LLVMBuildStore(b, LLVMConstNull(pointer), gep_bytes(comma_sep_slot, offsetof(SQJitStrBuf, heap_buf)));
            LLVMBuildStore(b, integer(0), gep_bytes(comma_sep_slot, offsetof(SQJitStrBuf, heap_cap)));
        }
        if(ab) LLVMDisposeBuilder(ab);

        auto load_str_ptr = [&](SQInteger r) -> LLVMValueRef {
            if(str_slots[r]) return LLVMBuildLoad2(b, pointer, gep_bytes(str_slots[r], offsetof(SQJitStrBuf, ptr)), "sp");
            return LLVMBuildLoad2(b, pointer, str_ptr_slots[r], "sp");
        };
        auto load_str_len = [&](SQInteger r) -> LLVMValueRef {
            if(str_slots[r]) return LLVMBuildLoad2(b, word, gep_bytes(str_slots[r], offsetof(SQJitStrBuf, len)), "sl");
            return LLVMBuildLoad2(b, word, str_len_slots[r], "sl");
        };
        auto store_str_view = [&](SQInteger r, LLVMValueRef sp, LLVMValueRef sl) {
            if(str_slots[r]) {
                LLVMBuildStore(b, sp, gep_bytes(str_slots[r], offsetof(SQJitStrBuf, ptr)));
                LLVMBuildStore(b, sl, gep_bytes(str_slots[r], offsetof(SQJitStrBuf, len)));
            } else {
                LLVMBuildStore(b, sp, str_ptr_slots[r]);
                LLVMBuildStore(b, sl, str_len_slots[r]);
            }
        };
        auto load_iarr_ptr = [&](SQInteger r) -> LLVMValueRef {
            return LLVMBuildLoad2(b, pointer, iarr_ptr_slots[r], "vec");
        };
        auto load_arr2d_ptr = [&](SQInteger r) -> LLVMValueRef {
            return LLVMBuildLoad2(b, pointer, arr2d_ptr_slots[r], "a2d");
        };
        auto load_tbl_ptr = [&](SQInteger r) -> LLVMValueRef {
            return LLVMBuildLoad2(b, pointer, tbl_ptr_slots[r], "tbl");
        };

        auto emit_cleanup = [&]() {
            for(SQInteger r = 0; r < fp->_stacksize; ++r) {
                if(str_slots[r] && bp.slot_mutated_str[r]) {
                    LLVMValueRef hb = LLVMBuildLoad2(b, pointer, gep_bytes(str_slots[r], offsetof(SQJitStrBuf, heap_buf)), "hb");
                    LLVMValueRef has_hb = LLVMBuildICmp(b, LLVMIntNE, hb, LLVMConstNull(pointer), "has_hb");
                    LLVMBasicBlockRef free_bb = LLVMAppendBasicBlockInContext(c, active_fn, "str_free");
                    LLVMBasicBlockRef cont_bb = LLVMAppendBasicBlockInContext(c, active_fn, "str_free_done");
                    LLVMBuildCondBr(b, has_hb, free_bb, cont_bb);
                    LLVMPositionBuilderAtEnd(b, free_bb);
                    helper((uintptr_t)&str_destroy, void_ty, {str_slots[r]});
                    LLVMBuildBr(b, cont_bb);
                    LLVMPositionBuilderAtEnd(b, cont_bb);
                }
                if(vec_slots[r]) helper((uintptr_t)&strvec_destroy, void_ty, {vec_slots[r]});
                if(iarr_slots[r]) helper((uintptr_t)&vector_destroy, void_ty, {iarr_slots[r]});
                if(arr2d_slots[r]) helper((uintptr_t)&arr2d_destroy, void_ty, {arr2d_slots[r]});
                if(tbl_slots[r]) helper((uintptr_t)&strtbl_destroy, void_ty, {tbl_slots[r]});
            }
        };

        auto guard = [&](LLVMValueRef cond) {
            LLVMBasicBlockRef cont = LLVMAppendBasicBlockInContext(c, active_fn, "ok");
            LLVMBuildCondBr(b, cond, cont, cleanup_fail_bb);
            LLVMPositionBuilderAtEnd(b, cont);
        };

        if(is_internal_body) {
            guard(LLVMBuildICmp(b, LLVMIntSLT, LLVMGetParam(active_fn, 0), integer(512), "depth_ok"));
        }

        // Bind parameters into local slots inside active_fn.
        for(SQInteger idx = 1; idx < fp->_nparameters; ++idx) {
            if(bp.param_kinds[idx] == PK_STR) {
                if(bp.slot_needs_str[idx]) {
                    LLVMValueRef sp = is_internal_body ? LLVMGetParam(active_fn, body_param_index[idx]) : outer_str_ptrs[idx];
                    LLVMValueRef sl = is_internal_body ? LLVMGetParam(active_fn, body_param_index[idx] + 1) : outer_str_lens[idx];
                    store_str_view(idx, sp, sl);
                }
            } else if(bp.param_kinds[idx] == PK_CURSOR) {
                LLVMValueRef pv = is_internal_body ? LLVMGetParam(active_fn, body_param_index[idx]) : outer_param_vals[idx];
                LLVMBuildStore(b, pv, cursor_slots[idx]);
            } else if(bp.param_kinds[idx] == PK_INT_ARR) {
                LLVMValueRef pv = LLVMGetParam(active_fn, body_param_index[idx]);
                if(iarr_ptr_slots[idx]) LLVMBuildStore(b, pv, iarr_ptr_slots[idx]);
            } else {
                LLVMValueRef pv = is_internal_body ? LLVMGetParam(active_fn, body_param_index[idx]) : outer_param_vals[idx];
                if(int_slots[idx]) LLVMBuildStore(b, pv, int_slots[idx]);
            }
        }
        LLVMBuildBr(b, blocks[0]);

        // Guard fail block.
        LLVMPositionBuilderAtEnd(b, cleanup_fail_bb);
        emit_cleanup();
        if(is_internal_body) {
            LLVMBuildStore(b, LLVMConstInt(byte, 0, false), LLVMGetParam(active_fn, 1));
            LLVMBuildRet(b, integer(0));
        } else {
            LLVMBuildRet(b, integer(SQ_JIT_NATIVE_GUARD_FAILED));
        }

        auto load_int = [&](SQInteger r) { return LLVMBuildLoad2(b, word, int_slots[r], "li"); };
        auto load_nonnull_int = [&](SQInteger r, StrValKind k) {
            LLVMValueRef v = load_int(r);
            if(k == VK_OPT_INT) guard(LLVMBuildICmp(b, LLVMIntSGE, v, integer(0), "not_null"));
            return v;
        };
        auto store_int = [&](SQInteger r, LLVMValueRef v) { LLVMBuildStore(b, v, int_slots[r]); };
        auto store_str_lit = [&](SQInteger r, SQInteger lit_idx) {
            SQString *s = _string(fp->_literals[lit_idx]);
            store_str_view(r, ptr_const((uintptr_t)s->_val), integer(s->_len));
        };
        auto lit_int = [&](SQInteger lit_idx) -> LLVMValueRef {
            const auto &o = fp->_literals[lit_idx];
            return integer(sq_type(o) == OT_NULL ? -1 : _integer(o));
        };
        auto cmp_int = [&](SQInteger op, LLVMValueRef left, LLVMValueRef right) -> LLVMValueRef {
            LLVMIntPredicate pred = op == CMP_G ? LLVMIntSGT : op == CMP_GE ? LLVMIntSGE :
                                    op == CMP_L ? LLVMIntSLT : LLVMIntSLE;
            return LLVMBuildICmp(b, pred, left, right, "cmp");
        };

        for(SQInteger ip = 0; ip < fp->_ninstructions; ++ip) {
            LLVMPositionBuilderAtEnd(b, blocks[ip]);
            if(bp.state[ip].empty()) {
                LLVMBuildUnreachable(b);
                continue;
            }
            const auto &in = bp.state[ip];
            const auto &i = fp->_instructions[ip];
            auto number = [&](SQInteger slot) { return load_nonnull_int(slot, in[slot].kind); };
            bool terminal = false;

            switch(i.op) {
            case _OP_LINE:
            case _OP_CLOSURE:
                break;
            case _OP_NEWOBJ:
                if(bp.newobj_kind[ip] == 2) {
                    LLVMBuildStore(b, iarr_slots[i._arg0], iarr_ptr_slots[i._arg0]);
                    LLVMBuildStore(b, integer(0), gep_bytes(iarr_slots[i._arg0], offsetof(NumericVector, size)));
                } else if(bp.newobj_kind[ip] >= 3 && bp.newobj_kind[ip] <= 5) {
                    LLVMBuildStore(b, tbl_slots[i._arg0], tbl_ptr_slots[i._arg0]);
                    helper((uintptr_t)&strtbl_clear, void_ty, {tbl_slots[i._arg0]});
                }
                break;
            case _OP_APPENDARRAY:
                if(bp.append_kind[ip] == 2) {
                    LLVMValueRef val;
                    if(i._arg2 == AAT_INT) val = integer((SQInt32)i._arg1);
                    else if(i._arg2 == AAT_BOOL) val = integer(i._arg1 ? 1 : 0);
                    else if(i._arg2 == AAT_LITERAL) val = lit_int(i._arg1);
                    else val = load_nonnull_int(i._arg1, in[i._arg1].kind);
                    LLVMValueRef vec = iarr_slots[i._arg0];
                    LLVMValueRef sz = LLVMBuildLoad2(b, word, gep_bytes(vec, offsetof(NumericVector, size)), "asz");
                    LLVMValueRef cap = LLVMBuildLoad2(b, word, gep_bytes(vec, offsetof(NumericVector, capacity)), "acap");
                    LLVMBasicBlockRef fast_bb = LLVMAppendBasicBlockInContext(c, active_fn, "app_fast");
                    LLVMBasicBlockRef slow_bb = LLVMAppendBasicBlockInContext(c, active_fn, "app_slow");
                    LLVMBasicBlockRef done_bb = LLVMAppendBasicBlockInContext(c, active_fn, "app_done");
                    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntULT, sz, cap, "has_cap"), fast_bb, slow_bb);
                    LLVMPositionBuilderAtEnd(b, fast_bb);
                    LLVMValueRef data = LLVMBuildLoad2(b, pointer, gep_bytes(vec, offsetof(NumericVector, data)), "adata");
                    LLVMValueRef cell = LLVMBuildInBoundsGEP2(b, word, data, &sz, 1, "acell");
                    LLVMBuildStore(b, val, cell);
                    LLVMBuildStore(b, LLVMBuildAdd(b, sz, integer(1), "nsz"), gep_bytes(vec, offsetof(NumericVector, size)));
                    LLVMBuildBr(b, done_bb);
                    LLVMPositionBuilderAtEnd(b, slow_bb);
                    LLVMValueRef ok = helper((uintptr_t)&vector_grow_append, word, {vec, val});
                    guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "grow_ok"));
                    LLVMBuildBr(b, done_bb);
                    LLVMPositionBuilderAtEnd(b, done_bb);
                }
                break;
            case _OP_LOADINT:
                store_int(i._arg0, integer((SQInt32)i._arg1));
                break;
            case _OP_LOADBOOL:
                store_int(i._arg0, integer(i._arg1 ? 1 : 0));
                break;
            case _OP_LOADNULLS:
                for(SQInteger k = 0; k < i._arg1; ++k) {
                    if(int_slots[i._arg0 + k]) store_int(i._arg0 + k, integer(-1));
                }
                break;
            case _OP_LOAD:
                if(sq_type(fp->_literals[i._arg1]) == OT_STRING) store_str_lit(i._arg0, i._arg1);
                else if(int_slots[i._arg0]) store_int(i._arg0, lit_int(i._arg1));
                break;
            case _OP_DLOAD:
                if(sq_type(fp->_literals[i._arg1]) == OT_STRING) store_str_lit(i._arg0, i._arg1);
                else if(int_slots[i._arg0]) store_int(i._arg0, lit_int(i._arg1));
                if(sq_type(fp->_literals[i._arg3]) == OT_STRING) store_str_lit(i._arg2, i._arg3);
                else if(int_slots[i._arg2]) store_int(i._arg2, lit_int(i._arg3));
                break;
            case _OP_MOVE:
            case _OP_DMOVE: {
                auto emit_mv = [&](SQInteger dst, SQInteger src, StrValKind k) {
                    if(k == VK_STR) {
                        if(!bp.slot_mutated_str[src]) {
                            store_str_view(dst, load_str_ptr(src), load_str_len(src));
                        } else {
                            LLVMValueRef ok = helper((uintptr_t)&str_move, word, {str_slots[dst], str_slots[src]});
                            guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "mv_ok"));
                        }
                    } else if(k == VK_INT || k == VK_OPT_INT) {
                        store_int(dst, load_nonnull_int(src, k));
                    } else if(k == VK_CURSOR) {
                        LLVMBuildStore(b, LLVMBuildLoad2(b, pointer, cursor_slots[src], "cmv"), cursor_slots[dst]);
                    } else if(k == VK_INT_ARR) {
                        LLVMBuildStore(b, load_iarr_ptr(src), iarr_ptr_slots[dst]);
                    } else if(k == VK_INT_ARR_2D) {
                        LLVMBuildStore(b, load_arr2d_ptr(src), arr2d_ptr_slots[dst]);
                    } else if(k == VK_STR_TBL || k == VK_STR_STR_TBL || k == VK_STR_ARR_TBL) {
                        LLVMBuildStore(b, load_tbl_ptr(src), tbl_ptr_slots[dst]);
                    }
                };
                emit_mv(i._arg0, i._arg1, in[i._arg1].kind);
                if(i.op == _OP_DMOVE) {
                    StrValKind k2 = (i._arg3 == i._arg0) ? in[i._arg1].kind : in[i._arg3].kind;
                    emit_mv(i._arg2, i._arg3, k2);
                }
                break;
            }
            case _OP_GET:
            case _OP_GETK: {
                SQInteger recv_reg = (i.op == _OP_GETK) ? i._arg2 : i._arg1;
                auto recv = in[recv_reg];
                if(recv.kind == VK_STR_TBL || recv.kind == VK_STR_STR_TBL || recv.kind == VK_STR_ARR_TBL) {
                    LLVMValueRef kp = nullptr, kl = nullptr;
                    if(i.op == _OP_GETK) {
                        SQString *s = _string(fp->_literals[i._arg1]);
                        kp = ptr_const((uintptr_t)s->_val);
                        kl = integer(s->_len);
                    } else {
                        kp = load_str_ptr(i._arg2);
                        kl = load_str_len(i._arg2);
                    }
                    if(recv.kind == VK_STR_TBL) {
                        LLVMValueRef ok = helper((uintptr_t)&strtbl_get, word, {load_tbl_ptr(recv_reg), kp, kl, tbl_out_tmp});
                        guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "tbl_get_ok"));
                        store_int(i._arg0, LLVMBuildLoad2(b, word, tbl_out_tmp, "tval"));
                    } else if(recv.kind == VK_STR_STR_TBL) {
                        LLVMValueRef ok = helper((uintptr_t)&strtbl_get_str, word, {load_tbl_ptr(recv_reg), kp, kl, tbl_kptr_tmp, tbl_klen_tmp});
                        guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "tbl_sget_ok"));
                        store_str_view(i._arg0, LLVMBuildLoad2(b, pointer, tbl_kptr_tmp, "tsvp"), LLVMBuildLoad2(b, word, tbl_klen_tmp, "tsvl"));
                    } else {
                        LLVMValueRef arr_p = helper((uintptr_t)&strtbl_get_arr, pointer, {load_tbl_ptr(recv_reg), kp, kl});
                        guard(LLVMBuildICmp(b, LLVMIntNE, arr_p, LLVMConstNull(pointer), "tbl_aget_ok"));
                        LLVMBuildStore(b, arr_p, iarr_ptr_slots[i._arg0]);
                    }
                    break;
                }
                LLVMValueRef idx = (i.op == _OP_GETK) ? integer(_integer(fp->_literals[i._arg1])) : load_nonnull_int(i._arg2, in[i._arg2].kind);
                if(recv.kind == VK_INT_ARR_2D) {
                    LLVMValueRef row_p = helper((uintptr_t)&arr2d_get_row, pointer, {load_arr2d_ptr(recv_reg), idx});
                    guard(LLVMBuildICmp(b, LLVMIntNE, row_p, LLVMConstNull(pointer), "a2d_get_ok"));
                    LLVMBuildStore(b, row_p, iarr_ptr_slots[i._arg0]);
                    break;
                }
                if(recv.kind == VK_LIT_ARR) {
                    const auto &arr = artifact->lit_arrays[lit_array_offset + recv.aux];
                    SQInteger count = (SQInteger)arr.size();
                    guard(LLVMBuildICmp(b, LLVMIntULT, idx, integer(count), "arr_idx_ok"));
                    LLVMValueRef base = ptr_const((uintptr_t)arr.data());
                    LLVMValueRef off = LLVMBuildMul(b, idx, integer(sizeof(SQJitStrView)), "off");
                    LLVMValueRef elem = LLVMBuildInBoundsGEP2(b, byte, base, &off, 1, "elem");
                    LLVMValueRef ep = LLVMBuildLoad2(b, pointer, gep_bytes(elem, offsetof(SQJitStrView, ptr)), "ep");
                    LLVMValueRef el = LLVMBuildLoad2(b, word, gep_bytes(elem, offsetof(SQJitStrView, len)), "el");
                    store_str_view(i._arg0, ep, el);
                } else if(recv.kind == VK_STR_VEC) {
                    LLVMValueRef vlen = LLVMBuildLoad2(b, word, gep_bytes(vec_slots[recv_reg], offsetof(SQJitStrVec, len)), "vlen");
                    guard(LLVMBuildICmp(b, LLVMIntULT, idx, vlen, "vec_idx_ok"));
                    LLVMValueRef items = LLVMBuildLoad2(b, pointer, gep_bytes(vec_slots[recv_reg], offsetof(SQJitStrVec, items)), "items");
                    LLVMValueRef off = LLVMBuildMul(b, idx, integer(sizeof(SQJitStrView)), "off");
                    LLVMValueRef elem = LLVMBuildInBoundsGEP2(b, byte, items, &off, 1, "elem");
                    LLVMValueRef ep = LLVMBuildLoad2(b, pointer, gep_bytes(elem, offsetof(SQJitStrView, ptr)), "ep");
                    LLVMValueRef el = LLVMBuildLoad2(b, word, gep_bytes(elem, offsetof(SQJitStrView, len)), "el");
                    store_str_view(i._arg0, ep, el);
                } else if(recv.kind == VK_INT_ARR) {
                    LLVMValueRef vec = load_iarr_ptr(recv_reg);
                    LLVMValueRef sz = LLVMBuildLoad2(b, word, gep_bytes(vec, offsetof(NumericVector, size)), "isz");
                    guard(LLVMBuildICmp(b, LLVMIntULT, idx, sz, "iarr_idx_ok"));
                    LLVMValueRef data = LLVMBuildLoad2(b, pointer, gep_bytes(vec, offsetof(NumericVector, data)), "idata");
                    LLVMValueRef cell = LLVMBuildInBoundsGEP2(b, word, data, &idx, 1, "icell");
                    store_int(i._arg0, LLVMBuildLoad2(b, word, cell, "ival"));
                } else if(recv.kind == VK_CURSOR) {
                    guard(LLVMBuildICmp(b, LLVMIntEQ, idx, integer(0), "cur_idx_ok"));
                    LLVMValueRef cp = LLVMBuildLoad2(b, pointer, cursor_slots[recv_reg], "cp");
                    store_int(i._arg0, LLVMBuildLoad2(b, word, cp, "cval"));
                } else { // VK_STR
                    LLVMValueRef slen = load_str_len(recv_reg);
                    LLVMValueRef is_neg = LLVMBuildICmp(b, LLVMIntSLT, idx, integer(0), "neg");
                    LLVMValueRef wrapped = LLVMBuildAdd(b, idx, slen, "wrapped");
                    LLVMValueRef eff = LLVMBuildSelect(b, is_neg, wrapped, idx, "eff");
                    guard(LLVMBuildICmp(b, LLVMIntULT, eff, slen, "str_idx_ok"));
                    LLVMValueRef sp = load_str_ptr(recv_reg);
                    LLVMValueRef ch_ptr = LLVMBuildInBoundsGEP2(b, byte, sp, &eff, 1, "chp");
                    LLVMValueRef ch = LLVMBuildZExt(b, LLVMBuildLoad2(b, byte, ch_ptr, "ch"), word, "ch64");
                    store_int(i._arg0, ch);
                }
                break;
            }
            case _OP_SET: {
                auto rk = in[i._arg1].kind;
                if(rk == VK_STR_STR_TBL) {
                    LLVMValueRef vp = load_str_ptr(i._arg3), vl = load_str_len(i._arg3);
                    LLVMValueRef ok = helper((uintptr_t)&strtbl_set_str, word, {
                        load_tbl_ptr(i._arg1), load_str_ptr(i._arg2), load_str_len(i._arg2),
                        vp, vl, integer(bp.slot_mutated_str[i._arg3] ? 1 : 0)
                    });
                    guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "tbl_sset_ok"));
                    if(i._arg0 != 255) store_str_view(i._arg0, vp, vl);
                    break;
                }
                if(rk == VK_STR_ARR_TBL) {
                    LLVMValueRef ap = load_iarr_ptr(i._arg3);
                    LLVMValueRef ok = helper((uintptr_t)&strtbl_newslot_arr, word, {
                        load_tbl_ptr(i._arg1), load_str_ptr(i._arg2), load_str_len(i._arg2),
                        ap, integer(bp.slot_mutated_str[i._arg2] ? 1 : 0)
                    });
                    guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "tbl_aset_ok"));
                    if(i._arg0 != 255) LLVMBuildStore(b, ap, iarr_ptr_slots[i._arg0]);
                    break;
                }
                if(rk == VK_INT_ARR_2D) {
                    LLVMValueRef idx = load_nonnull_int(i._arg2, in[i._arg2].kind);
                    LLVMValueRef ap = load_iarr_ptr(i._arg3);
                    LLVMValueRef ok = helper((uintptr_t)&arr2d_set_row, word, {load_arr2d_ptr(i._arg1), idx, ap});
                    guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "a2d_set_ok"));
                    if(i._arg0 != 255) LLVMBuildStore(b, ap, iarr_ptr_slots[i._arg0]);
                    break;
                }
                LLVMValueRef val = load_nonnull_int(i._arg3, in[i._arg3].kind);
                if(rk == VK_STR_TBL) {
                    LLVMValueRef ok = helper((uintptr_t)&strtbl_set, word, {
                        load_tbl_ptr(i._arg1), load_str_ptr(i._arg2), load_str_len(i._arg2), val
                    });
                    guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "tbl_set_ok"));
                    if(i._arg0 != 255) store_int(i._arg0, val);
                    break;
                }
                LLVMValueRef idx = load_nonnull_int(i._arg2, in[i._arg2].kind);
                if(rk == VK_CURSOR) {
                    guard(LLVMBuildICmp(b, LLVMIntEQ, idx, integer(0), "cur_set_ok"));
                    LLVMValueRef cp = LLVMBuildLoad2(b, pointer, cursor_slots[i._arg1], "cp");
                    LLVMBuildStore(b, val, cp);
                } else {
                    LLVMValueRef vec = load_iarr_ptr(i._arg1);
                    LLVMValueRef sz = LLVMBuildLoad2(b, word, gep_bytes(vec, offsetof(NumericVector, size)), "ssz");
                    guard(LLVMBuildICmp(b, LLVMIntULT, idx, sz, "set_idx_ok"));
                    LLVMValueRef data = LLVMBuildLoad2(b, pointer, gep_bytes(vec, offsetof(NumericVector, data)), "sdata");
                    LLVMValueRef cell = LLVMBuildInBoundsGEP2(b, word, data, &idx, 1, "scell");
                    LLVMBuildStore(b, val, cell);
                }
                if(i._arg0 != 255) store_int(i._arg0, val);
                break;
            }
            case _OP_NEWSLOT: {
                auto rk = in[i._arg1].kind;
                if(rk == VK_STR_STR_TBL) {
                    LLVMValueRef vp = load_str_ptr(i._arg3), vl = load_str_len(i._arg3);
                    LLVMValueRef ok = helper((uintptr_t)&strtbl_newslot_str, word, {
                        load_tbl_ptr(i._arg1), load_str_ptr(i._arg2), load_str_len(i._arg2),
                        vp, vl, integer(bp.slot_mutated_str[i._arg2] ? 1 : 0), integer(bp.slot_mutated_str[i._arg3] ? 1 : 0)
                    });
                    guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "tbl_snew_ok"));
                    if(i._arg0 != 255) store_str_view(i._arg0, vp, vl);
                    break;
                }
                if(rk == VK_STR_ARR_TBL) {
                    LLVMValueRef ap = load_iarr_ptr(i._arg3);
                    LLVMValueRef ok = helper((uintptr_t)&strtbl_newslot_arr, word, {
                        load_tbl_ptr(i._arg1), load_str_ptr(i._arg2), load_str_len(i._arg2),
                        ap, integer(bp.slot_mutated_str[i._arg2] ? 1 : 0)
                    });
                    guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "tbl_anew_ok"));
                    if(i._arg0 != 255) LLVMBuildStore(b, ap, iarr_ptr_slots[i._arg0]);
                    break;
                }
                LLVMValueRef val = load_nonnull_int(i._arg3, in[i._arg3].kind);
                LLVMValueRef ok = helper((uintptr_t)&strtbl_newslot, word, {
                    load_tbl_ptr(i._arg1), load_str_ptr(i._arg2), load_str_len(i._arg2),
                    val, integer(bp.slot_mutated_str[i._arg2] ? 1 : 0)
                });
                guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "tbl_new_ok"));
                if(i._arg0 != 255) store_int(i._arg0, val);
                break;
            }
            case _OP_EXISTS: {
                LLVMValueRef ex = helper((uintptr_t)&strtbl_exists, word, {
                    load_tbl_ptr(i._arg1), load_str_ptr(i._arg2), load_str_len(i._arg2)
                });
                store_int(i._arg0, ex);
                break;
            }
            case _OP_DELETE: {
                LLVMValueRef ok = helper((uintptr_t)&strtbl_delete, word, {
                    load_tbl_ptr(i._arg1), load_str_ptr(i._arg2), load_str_len(i._arg2), tbl_out_tmp
                });
                guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "tbl_del_ok"));
                if(i._arg0 != 255) store_int(i._arg0, LLVMBuildLoad2(b, word, tbl_out_tmp, "dval"));
                break;
            }
            case _OP_COMPARITH: {
                SQInteger selfidx = (SQInteger)(((SQUnsignedInteger)i._arg1 & 0xFFFF0000u) >> 16);
                SQInteger validx = (SQInteger)(i._arg1 & 0x0000FFFFu);
                LLVMValueRef idx = load_nonnull_int(i._arg2, in[i._arg2].kind);
                LLVMValueRef rhs = load_nonnull_int(validx, in[validx].kind);
                LLVMValueRef vec = load_iarr_ptr(selfidx);
                LLVMValueRef sz = LLVMBuildLoad2(b, word, gep_bytes(vec, offsetof(NumericVector, size)), "csz");
                guard(LLVMBuildICmp(b, LLVMIntULT, idx, sz, "comp_idx_ok"));
                LLVMValueRef data = LLVMBuildLoad2(b, pointer, gep_bytes(vec, offsetof(NumericVector, data)), "cdata");
                LLVMValueRef cell = LLVMBuildInBoundsGEP2(b, word, data, &idx, 1, "ccell");
                LLVMValueRef lhs = LLVMBuildLoad2(b, word, cell, "clhs");
                LLVMValueRef res = nullptr;
                if(i._arg3 == '+') res = LLVMBuildAdd(b, lhs, rhs, "cadd");
                else if(i._arg3 == '-') res = LLVMBuildSub(b, lhs, rhs, "csub");
                else if(i._arg3 == '*') res = LLVMBuildMul(b, lhs, rhs, "cmul");
                else {
                    guard(LLVMBuildICmp(b, LLVMIntNE, rhs, integer(0), "cnz"));
                    LLVMValueRef ov = LLVMBuildAnd(b,
                        LLVMBuildICmp(b, LLVMIntEQ, lhs, integer(INT64_MIN), "cmin"),
                        LLVMBuildICmp(b, LLVMIntEQ, rhs, integer(-1), "cm1"), "cov");
                    guard(LLVMBuildNot(b, ov, "csafe"));
                    res = (i._arg3 == '/') ? LLVMBuildSDiv(b, lhs, rhs, "cdiv") : LLVMBuildSRem(b, lhs, rhs, "crem");
                }
                LLVMBuildStore(b, res, cell);
                if(i._arg0 != 255) store_int(i._arg0, res);
                break;
            }
            case _OP_ADD: {
                auto lhs = in[i._arg2], rhs = in[i._arg1];
                if(lhs.kind == VK_INT || lhs.kind == VK_OPT_INT) {
                    store_int(i._arg0, LLVMBuildAdd(b, load_nonnull_int(i._arg2, lhs.kind), load_nonnull_int(i._arg1, rhs.kind), "add"));
                } else if(rhs.kind == VK_STR) {
                    LLVMValueRef ok = (i._arg0 == i._arg2)
                        ? helper((uintptr_t)&str_append, word, {str_slots[i._arg0], str_slots[i._arg1]})
                        : helper((uintptr_t)&str_concat, word, {str_slots[i._arg0], str_slots[i._arg2], str_slots[i._arg1]});
                    guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "cat_ok"));
                } else {
                    LLVMValueRef ok = helper((uintptr_t)&str_concat_int, word, {str_slots[i._arg0], str_slots[i._arg2], load_nonnull_int(i._arg1, rhs.kind)});
                    guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "cati_ok"));
                }
                break;
            }
            case _OP_SUB:
                store_int(i._arg0, LLVMBuildSub(b, load_nonnull_int(i._arg2, in[i._arg2].kind), load_nonnull_int(i._arg1, in[i._arg1].kind), "sub"));
                break;
            case _OP_MUL:
                store_int(i._arg0, LLVMBuildMul(b, load_nonnull_int(i._arg2, in[i._arg2].kind), load_nonnull_int(i._arg1, in[i._arg1].kind), "mul"));
                break;
            case _OP_DIV: case _OP_MOD: {
                LLVMValueRef left = number(i._arg2), right = number(i._arg1);
                guard(LLVMBuildICmp(b, LLVMIntNE, right, integer(0), "nonzero"));
                LLVMValueRef ov = LLVMBuildAnd(b,
                    LLVMBuildICmp(b, LLVMIntEQ, left, integer(INT64_MIN), "min"),
                    LLVMBuildICmp(b, LLVMIntEQ, right, integer(-1), "m1"), "ov");
                guard(LLVMBuildNot(b, ov, "safe_div"));
                store_int(i._arg0, i.op == _OP_DIV ? LLVMBuildSDiv(b, left, right, "div") : LLVMBuildSRem(b, left, right, "rem"));
                break;
            }
            case _OP_BITW: {
                LLVMValueRef left = number(i._arg2), right = number(i._arg1);
                LLVMValueRef v;
                if(i._arg3 == BW_AND) v = LLVMBuildAnd(b, left, right, "band");
                else if(i._arg3 == BW_OR) v = LLVMBuildOr(b, left, right, "bor");
                else if(i._arg3 == BW_XOR) v = LLVMBuildXor(b, left, right, "bxor");
                else {
                    right = LLVMBuildAnd(b, right, integer(63), "shift_count");
                    if(i._arg3 == BW_SHIFTL) v = LLVMBuildShl(b, left, right, "shl");
                    else if(i._arg3 == BW_SHIFTR) v = LLVMBuildAShr(b, left, right, "ashr");
                    else v = LLVMBuildLShr(b, left, right, "lshr");
                }
                store_int(i._arg0, v);
                break;
            }
            case _OP_NEG:
                store_int(i._arg0, LLVMBuildNeg(b, number(i._arg1), "neg"));
                break;
            case _OP_BWNOT:
                store_int(i._arg0, LLVMBuildNot(b, number(i._arg1), "bwnot"));
                break;
            case _OP_NOT:
                store_int(i._arg0, LLVMBuildZExt(b, LLVMBuildICmp(b,
                    in[i._arg1].kind == VK_OPT_INT ? LLVMIntSLE : LLVMIntEQ,
                    load_int(i._arg1), integer(0), "iz"), word, "lnot"));
                break;
            case _OP_INCL: case _OP_PINCL: {
                LLVMValueRef old = number(i._arg1);
                if(i.op == _OP_PINCL && i._arg0 != 255) store_int(i._arg0, old);
                store_int(i._arg1, LLVMBuildAdd(b, old, integer((signed char)i._arg3), "inc"));
                break;
            }
            case _OP_EQ: case _OP_NE: {
                auto lhs = in[i._arg2];
                LLVMValueRef eq = nullptr;
                if(lhs.kind == VK_STR) {
                    if(i._arg3) {
                        SQString *s = _string(fp->_literals[i._arg1]);
                        LLVMValueRef r = helper((uintptr_t)&str_eq_lit, word, {str_slots[i._arg2], ptr_const((uintptr_t)s->_val), integer(s->_len)});
                        eq = LLVMBuildICmp(b, i.op == _OP_EQ ? LLVMIntNE : LLVMIntEQ, r, integer(0), "seq");
                    } else {
                        LLVMValueRef r = helper((uintptr_t)&str_eq, word, {str_slots[i._arg2], str_slots[i._arg1]});
                        eq = LLVMBuildICmp(b, i.op == _OP_EQ ? LLVMIntNE : LLVMIntEQ, r, integer(0), "seq");
                    }
                } else {
                    const auto rhs = i._arg3 ? (sq_type(fp->_literals[i._arg1]) == OT_NULL ? VK_NULL : VK_INT)
                                             : in[i._arg1].kind;
                    if((lhs.kind == VK_INT && rhs == VK_NULL) || (lhs.kind == VK_NULL && rhs == VK_INT)) {
                        eq = LLVMConstInt(LLVMInt1TypeInContext(c), i.op == _OP_NE, false);
                    } else {
                        LLVMValueRef lv = lhs.kind == VK_NULL ? integer(-1) : load_int(i._arg2);
                        LLVMValueRef rv = i._arg3 ? lit_int(i._arg1) : (rhs == VK_NULL ? integer(-1) : load_int(i._arg1));
                        eq = LLVMBuildICmp(b, i.op == _OP_EQ ? LLVMIntEQ : LLVMIntNE, lv, rv, "ieq");
                        if(lhs.kind == VK_OPT_INT && rhs == VK_INT) {
                            LLVMValueRef present = LLVMBuildICmp(b, LLVMIntSGE, lv, integer(0), "present");
                            eq = LLVMBuildSelect(b, present, eq, LLVMConstInt(LLVMInt1TypeInContext(c), i.op == _OP_NE, false), "opt_eq");
                        }
                    }
                }
                store_int(i._arg0, LLVMBuildZExt(b, eq, word, "bool"));
                break;
            }
            case _OP_CMP:
                store_int(i._arg0, LLVMBuildZExt(b, cmp_int(i._arg3, number(i._arg2), number(i._arg1)), word, "cmpb"));
                break;
            case _OP_JCMP:
                LLVMBuildCondBr(b, cmp_int(i._arg3, number(i._arg2), number(i._arg0)), blocks[ip + 1], blocks[ip + 1 + i._arg1]);
                terminal = true;
                break;
            case _OP_JZ: {
                LLVMValueRef cond = (in[i._arg0].kind == VK_OPT_INT)
                    ? LLVMBuildICmp(b, LLVMIntSGT, load_int(i._arg0), integer(0), "opt_truth")
                    : LLVMBuildICmp(b, LLVMIntNE, load_int(i._arg0), integer(0), "truth");
                LLVMBuildCondBr(b, cond, blocks[ip + 1], blocks[ip + 1 + i._arg1]);
                terminal = true;
                break;
            }
            case _OP_JMP:
                LLVMBuildBr(b, blocks[ip + 1 + i._arg1]);
                terminal = true;
                break;
            case _OP_AND: case _OP_OR: {
                LLVMValueRef cond = LLVMBuildICmp(b, i.op == _OP_AND ? LLVMIntEQ : LLVMIntNE, load_int(i._arg2), integer(0), "short");
                LLVMBasicBlockRef taken = LLVMAppendBasicBlockInContext(c, active_fn, "short_taken");
                LLVMBuildCondBr(b, cond, taken, blocks[ip + 1]);
                LLVMPositionBuilderAtEnd(b, taken);
                store_int(i._arg0, load_int(i._arg2));
                LLVMBuildBr(b, blocks[ip + 1 + i._arg1]);
                terminal = true;
                break;
            }
            case _OP_PREPCALLK:
                if(i._arg2 != 0) {
                    auto k = in[i._arg2].kind;
                    if(k == VK_STR) {
                        if(!bp.slot_mutated_str[i._arg2]) {
                            store_str_view(i._arg3, load_str_ptr(i._arg2), load_str_len(i._arg2));
                        } else {
                            LLVMValueRef ok = helper((uintptr_t)&str_move, word, {str_slots[i._arg3], str_slots[i._arg2]});
                            guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "prep_mv"));
                        }
                    } else if(k == VK_INT) {
                        store_int(i._arg3, load_int(i._arg2));
                    } else if(k == VK_STR_VEC && i._arg3 != i._arg2) {
                        LLVMValueRef items = LLVMBuildLoad2(b, pointer, gep_bytes(vec_slots[i._arg2], offsetof(SQJitStrVec, items)), "vi");
                        LLVMValueRef vlen = LLVMBuildLoad2(b, word, gep_bytes(vec_slots[i._arg2], offsetof(SQJitStrVec, len)), "vl");
                        LLVMBuildStore(b, items, gep_bytes(vec_slots[i._arg3], offsetof(SQJitStrVec, items)));
                        LLVMBuildStore(b, vlen, gep_bytes(vec_slots[i._arg3], offsetof(SQJitStrVec, len)));
                    } else if(k == VK_INT_ARR && i._arg3 != i._arg2) {
                        LLVMBuildStore(b, load_iarr_ptr(i._arg2), iarr_ptr_slots[i._arg3]);
                    } else if(k == VK_STR_TBL && i._arg3 != i._arg2) {
                        LLVMBuildStore(b, load_tbl_ptr(i._arg2), tbl_ptr_slots[i._arg3]);
                    }
                }
                break;
            case _OP_CALL: {
                StrMethodKind mk = bp.call_method[ip];
                SQInteger base = i._arg2;
                SQInteger nargs = i._arg3;
                switch(mk) {
                case SM_STR_LEN:
                    if(i._arg0 != 255) {
                        store_int(i._arg0, load_str_len(base));
                    }
                    break;
                case SM_STR_FIND: {
                    LLVMValueRef start = (nargs == 3) ? load_nonnull_int(base + 2, in[base + 2].kind) : integer(0);
                    LLVMValueRef pos = helper((uintptr_t)&str_find, word, {str_slots[base], str_slots[base + 1], start});
                    if(i._arg0 != 255) store_int(i._arg0, pos);
                    break;
                }
                case SM_STR_SLICE: {
                    LLVMValueRef sidx = load_nonnull_int(base + 1, in[base + 1].kind);
                    LLVMValueRef eidx = (nargs == 3) ? load_nonnull_int(base + 2, in[base + 2].kind) : integer(0);
                    LLVMValueRef dst = (i._arg0 != 255) ? str_slots[i._arg0] : str_slots[base];
                    LLVMValueRef ok = helper((uintptr_t)&str_slice, word, {dst, str_slots[base], sidx, eidx, integer(nargs == 3 ? 1 : 0)});
                    guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "slice_ok"));
                    break;
                }
                case SM_STR_TOLOWER:
                    if(i._arg0 != 255) {
                        LLVMValueRef ok = helper((uintptr_t)&str_tolower, word, {str_slots[i._arg0], str_slots[base]});
                        guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "lo_ok"));
                    }
                    break;
                case SM_STR_TOUPPER:
                    if(i._arg0 != 255) {
                        LLVMValueRef ok = helper((uintptr_t)&str_toupper, word, {str_slots[i._arg0], str_slots[base]});
                        guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "hi_ok"));
                    }
                    break;
                case SM_INT_TOSTRING:
                    if(i._arg0 != 255) {
                        helper((uintptr_t)&str_from_int, word, {str_slots[i._arg0], load_int(base)});
                    }
                    break;
                case SM_ARR_LEN:
                    if(i._arg0 != 255) {
                        if(bp.call_lit_arr_id[ip] >= 0) {
                            store_int(i._arg0, integer((SQInteger)artifact->lit_arrays[lit_array_offset + bp.call_lit_arr_id[ip]].size()));
                        } else if(in[base].kind == VK_INT_ARR) {
                            LLVMValueRef vec = load_iarr_ptr(base);
                            LLVMValueRef isz = LLVMBuildLoad2(b, word, gep_bytes(vec, offsetof(NumericVector, size)), "isz");
                            store_int(i._arg0, isz);
                        } else {
                            LLVMValueRef vlen = LLVMBuildLoad2(b, word, gep_bytes(vec_slots[base], offsetof(SQJitStrVec, len)), "vlen");
                            store_int(i._arg0, vlen);
                        }
                    }
                    break;
                case SM_ARR_JOIN:
                    if(i._arg0 != 255) {
                        LLVMValueRef sep = (nargs == 2) ? str_slots[base + 1] : comma_sep_slot;
                        LLVMValueRef ok;
                        if(bp.call_lit_arr_id[ip] >= 0) {
                            const auto &arr = artifact->lit_arrays[lit_array_offset + bp.call_lit_arr_id[ip]];
                            ok = helper((uintptr_t)&lit_arr_join, word, {str_slots[i._arg0], ptr_const((uintptr_t)arr.data()), integer((SQInteger)arr.size()), sep});
                        } else {
                            ok = helper((uintptr_t)&strvec_join, word, {str_slots[i._arg0], vec_slots[base], sep});
                        }
                        guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "join_ok"));
                    }
                    break;
                case SM_IARR_APPEND: {
                    LLVMValueRef vec = load_iarr_ptr(base);
                    LLVMValueRef val = load_nonnull_int(base + 1, in[base + 1].kind);
                    LLVMValueRef sz = LLVMBuildLoad2(b, word, gep_bytes(vec, offsetof(NumericVector, size)), "apsz");
                    LLVMValueRef cap = LLVMBuildLoad2(b, word, gep_bytes(vec, offsetof(NumericVector, capacity)), "apcap");
                    LLVMBasicBlockRef fast_bb = LLVMAppendBasicBlockInContext(c, active_fn, "iap_fast");
                    LLVMBasicBlockRef slow_bb = LLVMAppendBasicBlockInContext(c, active_fn, "iap_slow");
                    LLVMBasicBlockRef done_bb = LLVMAppendBasicBlockInContext(c, active_fn, "iap_done");
                    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntULT, sz, cap, "iap_cap"), fast_bb, slow_bb);
                    LLVMPositionBuilderAtEnd(b, fast_bb);
                    LLVMValueRef data = LLVMBuildLoad2(b, pointer, gep_bytes(vec, offsetof(NumericVector, data)), "iap_data");
                    LLVMBuildStore(b, val, LLVMBuildInBoundsGEP2(b, word, data, &sz, 1, "iap_cell"));
                    LLVMBuildStore(b, LLVMBuildAdd(b, sz, integer(1), "iap_nsz"), gep_bytes(vec, offsetof(NumericVector, size)));
                    LLVMBuildBr(b, done_bb);
                    LLVMPositionBuilderAtEnd(b, slow_bb);
                    LLVMValueRef ok = helper((uintptr_t)&vector_grow_append, word, {vec, val});
                    guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "iap_ok"));
                    LLVMBuildBr(b, done_bb);
                    LLVMPositionBuilderAtEnd(b, done_bb);
                    break;
                }
                case SM_IARR_FILTER: {
                    const auto &sub = plan.sub_callees[bp.call_sub_id[ip]];
                    LLVMValueRef ok_ptr = is_internal_body ? LLVMGetParam(active_fn, 1) : sub_ok_flag;
                    if(!is_internal_body) LLVMBuildStore(b, LLVMConstInt(byte, 1, false), ok_ptr);
                    LLVMValueRef src = load_iarr_ptr(base);
                    SQInteger dst_reg = (i._arg0 != 255) ? i._arg0 : base;
                    LLVMValueRef dst = iarr_slots[dst_reg];
                    LLVMValueRef src_sz = LLVMBuildLoad2(b, word, gep_bytes(src, offsetof(NumericVector, size)), "flt_sz");
                    LLVMValueRef src_data = LLVMBuildLoad2(b, pointer, gep_bytes(src, offsetof(NumericVector, data)), "flt_data");
                    LLVMBuildStore(b, integer(0), gep_bytes(dst, offsetof(NumericVector, size)));
                    LLVMBuildStore(b, dst, iarr_ptr_slots[dst_reg]);
                    LLVMBasicBlockRef pre_bb = LLVMGetInsertBlock(b);
                    LLVMBasicBlockRef hdr_bb = LLVMAppendBasicBlockInContext(c, active_fn, "flt_hdr");
                    LLVMBasicBlockRef body_bb = LLVMAppendBasicBlockInContext(c, active_fn, "flt_body");
                    LLVMBasicBlockRef push_bb = LLVMAppendBasicBlockInContext(c, active_fn, "flt_push");
                    LLVMBasicBlockRef fast_bb = LLVMAppendBasicBlockInContext(c, active_fn, "flt_fast");
                    LLVMBasicBlockRef slow_bb = LLVMAppendBasicBlockInContext(c, active_fn, "flt_slow");
                    LLVMBasicBlockRef step_bb = LLVMAppendBasicBlockInContext(c, active_fn, "flt_step");
                    LLVMBasicBlockRef done_bb = LLVMAppendBasicBlockInContext(c, active_fn, "flt_done");
                    LLVMBuildBr(b, hdr_bb);
                    LLVMPositionBuilderAtEnd(b, hdr_bb);
                    LLVMValueRef idx = LLVMBuildPhi(b, word, "flt_i");
                    LLVMValueRef zero = integer(0);
                    LLVMAddIncoming(idx, &zero, &pre_bb, 1);
                    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntSLT, idx, src_sz, "flt_cond"), body_bb, done_bb);
                    LLVMPositionBuilderAtEnd(b, body_bb);
                    LLVMValueRef elem = LLVMBuildLoad2(b, word, LLVMBuildInBoundsGEP2(b, word, src_data, &idx, 1, "flt_ep"), "flt_ev");
                    LLVMValueRef sargs[] = {integer(0), ok_ptr, idx, elem};
                    LLVMValueRef keep = LLVMBuildCall2(b, sub.fn_type, sub.fn_val, sargs, 4, "flt_k");
                    guard(LLVMBuildICmp(b, LLVMIntNE, LLVMBuildLoad2(b, byte, ok_ptr, "flt_ok"), LLVMConstInt(byte, 0, false), "flt_okb"));
                    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntNE, keep, integer(0), "flt_kb"), push_bb, step_bb);
                    LLVMPositionBuilderAtEnd(b, push_bb);
                    LLVMValueRef dsz = LLVMBuildLoad2(b, word, gep_bytes(dst, offsetof(NumericVector, size)), "flt_dsz");
                    LLVMValueRef dcap = LLVMBuildLoad2(b, word, gep_bytes(dst, offsetof(NumericVector, capacity)), "flt_dcap");
                    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntULT, dsz, dcap, "flt_cap"), fast_bb, slow_bb);
                    LLVMPositionBuilderAtEnd(b, fast_bb);
                    LLVMValueRef ddata = LLVMBuildLoad2(b, pointer, gep_bytes(dst, offsetof(NumericVector, data)), "flt_dd");
                    LLVMBuildStore(b, elem, LLVMBuildInBoundsGEP2(b, word, ddata, &dsz, 1, "flt_dc"));
                    LLVMBuildStore(b, LLVMBuildAdd(b, dsz, integer(1), "flt_ndsz"), gep_bytes(dst, offsetof(NumericVector, size)));
                    LLVMBuildBr(b, step_bb);
                    LLVMPositionBuilderAtEnd(b, slow_bb);
                    LLVMValueRef gok = helper((uintptr_t)&vector_grow_append, word, {dst, elem});
                    guard(LLVMBuildICmp(b, LLVMIntNE, gok, integer(0), "flt_gok"));
                    LLVMBuildBr(b, step_bb);
                    LLVMPositionBuilderAtEnd(b, step_bb);
                    LLVMValueRef nxt = LLVMBuildAdd(b, idx, integer(1), "flt_nxt");
                    LLVMAddIncoming(idx, &nxt, &step_bb, 1);
                    LLVMBuildBr(b, hdr_bb);
                    LLVMPositionBuilderAtEnd(b, done_bb);
                    break;
                }
                case SM_IARR_MAP: {
                    const auto &sub = plan.sub_callees[bp.call_sub_id[ip]];
                    LLVMValueRef ok_ptr = is_internal_body ? LLVMGetParam(active_fn, 1) : sub_ok_flag;
                    if(!is_internal_body) LLVMBuildStore(b, LLVMConstInt(byte, 1, false), ok_ptr);
                    LLVMValueRef src = load_iarr_ptr(base);
                    SQInteger dst_reg = (i._arg0 != 255) ? i._arg0 : base;
                    LLVMValueRef dst = iarr_slots[dst_reg];
                    LLVMValueRef src_sz = LLVMBuildLoad2(b, word, gep_bytes(src, offsetof(NumericVector, size)), "map_sz");
                    LLVMValueRef src_data = LLVMBuildLoad2(b, pointer, gep_bytes(src, offsetof(NumericVector, data)), "map_data");
                    LLVMValueRef init_ok = helper((uintptr_t)&vector_init_fill, word, {dst, src_sz, integer(0)});
                    guard(LLVMBuildICmp(b, LLVMIntNE, init_ok, integer(0), "map_iok"));
                    LLVMBuildStore(b, dst, iarr_ptr_slots[dst_reg]);
                    LLVMValueRef dst_data = LLVMBuildLoad2(b, pointer, gep_bytes(dst, offsetof(NumericVector, data)), "map_dd");
                    LLVMBasicBlockRef pre_bb = LLVMGetInsertBlock(b);
                    LLVMBasicBlockRef hdr_bb = LLVMAppendBasicBlockInContext(c, active_fn, "map_hdr");
                    LLVMBasicBlockRef body_bb = LLVMAppendBasicBlockInContext(c, active_fn, "map_body");
                    LLVMBasicBlockRef done_bb = LLVMAppendBasicBlockInContext(c, active_fn, "map_done");
                    LLVMBuildBr(b, hdr_bb);
                    LLVMPositionBuilderAtEnd(b, hdr_bb);
                    LLVMValueRef idx = LLVMBuildPhi(b, word, "map_i");
                    LLVMValueRef zero = integer(0);
                    LLVMAddIncoming(idx, &zero, &pre_bb, 1);
                    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntSLT, idx, src_sz, "map_cond"), body_bb, done_bb);
                    LLVMPositionBuilderAtEnd(b, body_bb);
                    LLVMValueRef elem = LLVMBuildLoad2(b, word, LLVMBuildInBoundsGEP2(b, word, src_data, &idx, 1, "map_ep"), "map_ev");
                    LLVMValueRef sargs[] = {integer(0), ok_ptr, elem};
                    LLVMValueRef mapped = LLVMBuildCall2(b, sub.fn_type, sub.fn_val, sargs, 3, "map_v");
                    guard(LLVMBuildICmp(b, LLVMIntNE, LLVMBuildLoad2(b, byte, ok_ptr, "map_ok"), LLVMConstInt(byte, 0, false), "map_okb"));
                    LLVMBuildStore(b, mapped, LLVMBuildInBoundsGEP2(b, word, dst_data, &idx, 1, "map_dc"));
                    LLVMValueRef nxt = LLVMBuildAdd(b, idx, integer(1), "map_nxt");
                    LLVMBasicBlockRef back_bb = LLVMGetInsertBlock(b);
                    LLVMAddIncoming(idx, &nxt, &back_bb, 1);
                    LLVMBuildBr(b, hdr_bb);
                    LLVMPositionBuilderAtEnd(b, done_bb);
                    break;
                }
                case SM_IARR_REDUCE: {
                    const auto &sub = plan.sub_callees[bp.call_sub_id[ip]];
                    LLVMValueRef ok_ptr = is_internal_body ? LLVMGetParam(active_fn, 1) : sub_ok_flag;
                    if(!is_internal_body) LLVMBuildStore(b, LLVMConstInt(byte, 1, false), ok_ptr);
                    LLVMValueRef src = load_iarr_ptr(base);
                    LLVMValueRef src_sz = LLVMBuildLoad2(b, word, gep_bytes(src, offsetof(NumericVector, size)), "red_sz");
                    LLVMValueRef src_data = LLVMBuildLoad2(b, pointer, gep_bytes(src, offsetof(NumericVector, data)), "red_data");
                    LLVMValueRef init_acc = nullptr, init_idx = nullptr;
                    if(nargs == 3) {
                        init_acc = load_nonnull_int(base + 2, in[base + 2].kind);
                        init_idx = integer(0);
                    } else {
                        guard(LLVMBuildICmp(b, LLVMIntSGT, src_sz, integer(0), "red_ne"));
                        LLVMValueRef z0 = integer(0);
                        init_acc = LLVMBuildLoad2(b, word, LLVMBuildInBoundsGEP2(b, word, src_data, &z0, 1, "red_p0"), "red_v0");
                        init_idx = integer(1);
                    }
                    LLVMBasicBlockRef pre_bb = LLVMGetInsertBlock(b);
                    LLVMBasicBlockRef hdr_bb = LLVMAppendBasicBlockInContext(c, active_fn, "red_hdr");
                    LLVMBasicBlockRef body_bb = LLVMAppendBasicBlockInContext(c, active_fn, "red_body");
                    LLVMBasicBlockRef done_bb = LLVMAppendBasicBlockInContext(c, active_fn, "red_done");
                    LLVMBuildBr(b, hdr_bb);
                    LLVMPositionBuilderAtEnd(b, hdr_bb);
                    LLVMValueRef idx = LLVMBuildPhi(b, word, "red_i");
                    LLVMValueRef acc = LLVMBuildPhi(b, word, "red_acc");
                    LLVMAddIncoming(idx, &init_idx, &pre_bb, 1);
                    LLVMAddIncoming(acc, &init_acc, &pre_bb, 1);
                    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntSLT, idx, src_sz, "red_cond"), body_bb, done_bb);
                    LLVMPositionBuilderAtEnd(b, body_bb);
                    LLVMValueRef elem = LLVMBuildLoad2(b, word, LLVMBuildInBoundsGEP2(b, word, src_data, &idx, 1, "red_ep"), "red_ev");
                    LLVMValueRef sargs[] = {integer(0), ok_ptr, acc, elem};
                    LLVMValueRef nacc = LLVMBuildCall2(b, sub.fn_type, sub.fn_val, sargs, 4, "red_na");
                    guard(LLVMBuildICmp(b, LLVMIntNE, LLVMBuildLoad2(b, byte, ok_ptr, "red_ok"), LLVMConstInt(byte, 0, false), "red_okb"));
                    LLVMValueRef nxt = LLVMBuildAdd(b, idx, integer(1), "red_nxt");
                    LLVMBasicBlockRef back_bb = LLVMGetInsertBlock(b);
                    LLVMAddIncoming(idx, &nxt, &back_bb, 1);
                    LLVMAddIncoming(acc, &nacc, &back_bb, 1);
                    LLVMBuildBr(b, hdr_bb);
                    LLVMPositionBuilderAtEnd(b, done_bb);
                    if(i._arg0 != 255) store_int(i._arg0, acc);
                    break;
                }
                case SM_TBL_LEN:
                    if(i._arg0 != 255) {
                        LLVMValueRef tbl = load_tbl_ptr(base);
                        LLVMValueRef tlen = LLVMBuildLoad2(b, word, gep_bytes(tbl, offsetof(SQJitStrIntTable, count)), "tlen");
                        store_int(i._arg0, tlen);
                    }
                    break;
                case SM_ROOT_SPLIT: {
                    LLVMValueRef skip = (nargs == 4) ? load_int(base + 3) : integer(0);
                    LLVMValueRef dst = (i._arg0 != 255) ? vec_slots[i._arg0] : vec_slots[base];
                    LLVMValueRef ok = helper((uintptr_t)&strvec_split, word, {dst, str_slots[base + 1], str_slots[base + 2], skip});
                    guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "split_ok"));
                    break;
                }
                case SM_ROOT_ARRAY: {
                    LLVMValueRef cnt = load_nonnull_int(base + 1, in[base + 1].kind);
                    SQInteger dst_reg = (i._arg0 != 255) ? i._arg0 : base;
                    if(nargs == 3 && in[base + 2].kind == VK_NULL) {
                        LLVMBuildStore(b, arr2d_slots[dst_reg], arr2d_ptr_slots[dst_reg]);
                        LLVMValueRef ok = helper((uintptr_t)&arr2d_init_null, word, {arr2d_slots[dst_reg], cnt});
                        guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "arr2d_ok"));
                    } else {
                        LLVMValueRef fill = (nargs == 3) ? load_nonnull_int(base + 2, in[base + 2].kind) : integer(0);
                        LLVMBuildStore(b, iarr_slots[dst_reg], iarr_ptr_slots[dst_reg]);
                        LLVMValueRef ok = helper((uintptr_t)&vector_init_fill, word, {iarr_slots[dst_reg], cnt, fill});
                        guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "arr_ok"));
                    }
                    break;
                }
                case SM_SUB_CALL: {
                    const auto &sub = plan.sub_callees[bp.call_sub_id[ip]];
                    LLVMValueRef ok_ptr = is_internal_body ? LLVMGetParam(active_fn, 1) : sub_ok_flag;
                    if(!is_internal_body) LLVMBuildStore(b, LLVMConstInt(byte, 1, false), ok_ptr);
                    LLVMValueRef next_depth = is_internal_body
                        ? LLVMBuildAdd(b, LLVMGetParam(active_fn, 0), integer(1), "sub_depth")
                        : integer(0);
                    std::vector<LLVMValueRef> sargs = {next_depth, ok_ptr};
                    for(SQInteger n = 1; n < nargs; ++n) {
                        SQInteger arg_reg = base + n;
                        StrParamKind pk = sub.plan->param_kinds[n];
                        if(pk == PK_STR) {
                            sargs.push_back(load_str_ptr(arg_reg));
                            sargs.push_back(load_str_len(arg_reg));
                        } else if(pk == PK_INT_ARR) {
                            sargs.push_back(load_iarr_ptr(arg_reg));
                        } else if(pk == PK_CURSOR) {
                            if(in[arg_reg].kind == VK_CURSOR) {
                                sargs.push_back(LLVMBuildLoad2(b, pointer, cursor_slots[arg_reg], "cp_arg"));
                            } else {
                                LLVMValueRef vec = load_iarr_ptr(arg_reg);
                                LLVMValueRef sz = LLVMBuildLoad2(b, word, gep_bytes(vec, offsetof(NumericVector, size)), "sub_sz");
                                guard(LLVMBuildICmp(b, LLVMIntEQ, sz, integer(1), "sub_cur_sz1"));
                                LLVMValueRef data = LLVMBuildLoad2(b, pointer, gep_bytes(vec, offsetof(NumericVector, data)), "sub_data");
                                sargs.push_back(data);
                            }
                        } else {
                            sargs.push_back(load_nonnull_int(arg_reg, in[arg_reg].kind));
                        }
                    }
                    LLVMValueRef res = LLVMBuildCall2(b, sub.fn_type, sub.fn_val, sargs.data(), (unsigned)sargs.size(), "subc");
                    guard(LLVMBuildICmp(b, LLVMIntNE, LLVMBuildLoad2(b, byte, ok_ptr, "sub_ok"), LLVMConstInt(byte, 0, false), "sub_ok_b"));
                    if(i._arg0 != 255) store_int(i._arg0, res);
                    break;
                }
                default:
                    return false;
                }
                break;
            }
            case SQJIT_OP_SELF_CALL: {
                std::vector<LLVMValueRef> sargs = {
                    LLVMBuildAdd(b, LLVMGetParam(body_self_fn, 0), integer(1), "next_depth"),
                    LLVMGetParam(body_self_fn, 1)
                };
                for(SQInteger n = 1; n < fp->_nparameters; ++n) {
                    SQInteger arg_reg = i._arg1 + n;
                    if(bp.param_kinds[n] == PK_STR) {
                        sargs.push_back(load_str_ptr(arg_reg));
                        sargs.push_back(load_str_len(arg_reg));
                    } else if(bp.param_kinds[n] == PK_CURSOR) {
                        sargs.push_back(LLVMBuildLoad2(b, pointer, cursor_slots[arg_reg], "cp_arg"));
                    } else if(bp.param_kinds[n] == PK_INT_ARR) {
                        sargs.push_back(load_iarr_ptr(arg_reg));
                    } else {
                        sargs.push_back(load_nonnull_int(arg_reg, in[arg_reg].kind));
                    }
                }
                LLVMValueRef res = LLVMBuildCall2(b, body_self_type, body_self_fn, sargs.data(), (unsigned)sargs.size(), "sc");
                guard(LLVMBuildICmp(b, LLVMIntNE, LLVMBuildLoad2(b, byte, LLVMGetParam(body_self_fn, 1), "sc_ok"), LLVMConstInt(byte, 0, false), "sc_ok_b"));
                if(i._arg3) {
                    emit_cleanup();
                    LLVMBuildRet(b, res);
                    terminal = true;
                } else if(i._arg0 != 255) {
                    store_int(i._arg0, res);
                }
                break;
            }
            case _OP_POSTFOREACH:
                LLVMBuildUnreachable(b);
                terminal = true;
                break;
            case _OP_FOREACH: {
                auto ck = in[i._arg0].kind;
                LLVMValueRef raw_idx = load_int(i._arg2 + 2);
                LLVMValueRef is_neg = LLVMBuildICmp(b, LLVMIntSLT, raw_idx, integer(0), "fe_neg");
                LLVMValueRef idx = LLVMBuildSelect(b, is_neg, integer(0), raw_idx, "fe_idx");
                LLVMBasicBlockRef exit_bb = blocks[ip + 1 + i._arg1];
                LLVMBasicBlockRef body_bb = blocks[ip + 2];
                LLVMBasicBlockRef step_bb = LLVMAppendBasicBlockInContext(c, active_fn, "fe_step");
                if(ck == VK_INT_ARR) {
                    LLVMValueRef vec = load_iarr_ptr(i._arg0);
                    LLVMValueRef sz = LLVMBuildLoad2(b, word, gep_bytes(vec, offsetof(NumericVector, size)), "fe_sz");
                    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntSGE, idx, sz, "fe_done"), exit_bb, step_bb);
                    LLVMPositionBuilderAtEnd(b, step_bb);
                    LLVMValueRef data = LLVMBuildLoad2(b, pointer, gep_bytes(vec, offsetof(NumericVector, data)), "fe_data");
                    LLVMValueRef elem = LLVMBuildLoad2(b, word, LLVMBuildInBoundsGEP2(b, word, data, &idx, 1, "fe_ep"), "fe_val");
                    store_int(i._arg2, idx);
                    store_int(i._arg2 + 1, elem);
                    store_int(i._arg2 + 2, LLVMBuildAdd(b, idx, integer(1), "fe_nxt"));
                    LLVMBuildBr(b, body_bb);
                } else if(ck == VK_LIT_ARR || ck == VK_STR_TBL) {
                    const auto &recv = in[i._arg0];
                    auto id = ck == VK_STR_TBL ? bp.table_order[recv.sub_id] : recv.aux;
                    const auto &arr = artifact->lit_arrays[lit_array_offset + id];
                    LLVMValueRef sz = integer((SQInteger)arr.size());
                    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntSGE, idx, sz, "fe_done"), exit_bb, step_bb);
                    LLVMPositionBuilderAtEnd(b, step_bb);
                    LLVMValueRef elem_off = LLVMBuildMul(b, idx, integer((SQInteger)sizeof(SQJitStrView)), "fe_off");
                    LLVMValueRef base_p = ptr_const((uintptr_t)arr.data());
                    LLVMValueRef view_p = LLVMBuildInBoundsGEP2(b, byte, base_p, &elem_off, 1, "fe_vp");
                    LLVMValueRef sp = LLVMBuildLoad2(b, pointer, gep_bytes(view_p, offsetof(SQJitStrView, ptr)), "fe_sp");
                    LLVMValueRef sl = LLVMBuildLoad2(b, word, gep_bytes(view_p, offsetof(SQJitStrView, len)), "fe_sl");
                    if(ck == VK_STR_TBL) {
                        // Only the key sequence is fixed. Earlier iterations
                        // may have changed the value under the current key.
                        LLVMValueRef ok = helper((uintptr_t)&strtbl_get, word, {load_tbl_ptr(i._arg0), sp, sl, tbl_out_tmp});
                        guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "fe_found"));
                        store_str_view(i._arg2, sp, sl);
                        store_int(i._arg2 + 1, LLVMBuildLoad2(b, word, tbl_out_tmp, "fe_val"));
                    } else {
                        store_int(i._arg2, idx);
                        store_str_view(i._arg2 + 1, sp, sl);
                    }
                    store_int(i._arg2 + 2, LLVMBuildAdd(b, idx, integer(1), "fe_nxt"));
                    LLVMBuildBr(b, body_bb);
                } else if(ck == VK_STR_VEC) {
                    LLVMValueRef sz = LLVMBuildLoad2(b, word, gep_bytes(vec_slots[i._arg0], offsetof(SQJitStrVec, len)), "fe_vsz");
                    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntSGE, idx, sz, "fe_done"), exit_bb, step_bb);
                    LLVMPositionBuilderAtEnd(b, step_bb);
                    LLVMValueRef items = LLVMBuildLoad2(b, pointer, gep_bytes(vec_slots[i._arg0], offsetof(SQJitStrVec, items)), "fe_items");
                    LLVMValueRef elem_off = LLVMBuildMul(b, idx, integer((SQInteger)sizeof(SQJitStrView)), "fe_off");
                    LLVMValueRef view_p = LLVMBuildInBoundsGEP2(b, byte, items, &elem_off, 1, "fe_vp");
                    LLVMValueRef sp = LLVMBuildLoad2(b, pointer, gep_bytes(view_p, offsetof(SQJitStrView, ptr)), "fe_sp");
                    LLVMValueRef sl = LLVMBuildLoad2(b, word, gep_bytes(view_p, offsetof(SQJitStrView, len)), "fe_sl");
                    store_int(i._arg2, idx);
                    store_str_view(i._arg2 + 1, sp, sl);
                    store_int(i._arg2 + 2, LLVMBuildAdd(b, idx, integer(1), "fe_nxt"));
                    LLVMBuildBr(b, body_bb);
                }
                terminal = true;
                break;
            }
            case _OP_RETURN: {
                if(i._arg0 == 255) {
                    if(is_internal_body) {
                        emit_cleanup();
                        LLVMBuildRet(b, integer(0));
                    } else {
                        LLVMBuildUnreachable(b);
                    }
                    terminal = true;
                    break;
                }
                LLVMValueRef ret_val = load_int(i._arg1);
                emit_cleanup();
                if(is_internal_body) {
                    LLVMBuildRet(b, ret_val);
                } else {
                    for(SQInteger idx = 1; idx < fp->_nparameters; ++idx) {
                        if(outer_cursor_allocas[idx]) {
                            helper((uintptr_t)&write_cursor_param, void_ty, {LLVMGetParam(fn, 0), integer(idx), LLVMBuildLoad2(b, word, outer_cursor_allocas[idx], "cv_out")});
                        }
                    }
                    LLVMTypeRef pub_types[] = {pointer, word, word, pointer, word};
                    auto pub_ty = LLVMFunctionType(word, pub_types, 5, false);
                    LLVMValueRef pub_args[] = {
                        LLVMGetParam(fn, 1),
                        ret_val,
                        integer(SQ_JIT_SLOT_INT),
                        ptr_const((uintptr_t)&sqjit_context(p->_sharedstate)),
                        integer(0)
                    };
                    LLVMBuildRet(b, LLVMBuildCall2(b, pub_ty, ptr_const((uintptr_t)&publish), pub_args, 5, "publish"));
                }
                terminal = true;
                break;
            }
            default:
                return false;
            }
            if(!terminal) LLVMBuildBr(b, blocks[ip + 1]);
        }
        return true;
    };

    for(const auto &sub : plan.sub_callees) {
        if(!sub.analyzed) continue;
        if(!emit_body(*sub.plan, sub.fn_val, true, sub.fn_type, sub.fn_val,
                      sub.param_index, sub.lit_array_offset, nullptr)) {
            return false;
        }
    }
    if(!emit_body(plan, plan.has_self_calls ? self_fn : fn, plan.has_self_calls,
                  self_type, self_fn, self_param_index, 0, last_outer_bb)) {
        return false;
    }

    char *error = nullptr;
    if(LLVMVerifyModule(ir.module, LLVMReturnStatusAction, &error)) {
        std::string msg = error ? error : "LLVM string IR verification failed";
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
    native->_code.SetExternal((void *)(uintptr_t)code, artifact.release(), StrArtifact::release);
    native->_stack_live_slots = p->_nparameters;
    native->_stack_storage_slots = p->_nparameters;
    return true;
}
