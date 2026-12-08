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

static void str_init(SQJitStrBuf *b) {
    b->ptr = "";
    b->len = 0;
    b->heap_buf = nullptr;
    b->heap_cap = 0;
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

static SQInteger str_find(const SQJitStrBuf *hay, const SQJitStrBuf *needle, SQInteger start) {
    SQInteger hlen = hay->len;
    if(start < 0 || start >= hlen) return -1;
    SQInteger nlen = needle->len;
    if(nlen == 0) return start;
    if(nlen > hlen - start) return -1;
    const char *h = hay->ptr + start;
    SQInteger rem = hlen - start;
    if(nlen == 1) {
        const void *hit = std::memchr(h, (unsigned char)needle->ptr[0], (size_t)rem);
        return hit ? (SQInteger)((const char *)hit - hay->ptr) : -1;
    }
    const char *limit = hay->ptr + hlen - nlen + 1;
    const char *cur = h;
    unsigned char first = (unsigned char)needle->ptr[0];
    while(cur < limit) {
        const void *hit = std::memchr(cur, first, (size_t)(limit - cur));
        if(!hit) return -1;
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
    SQInteger slen = src->len;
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
    SM_ROOT_SPLIT,
    SM_ROOT_ARRAY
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
    SG_ROOT_ARRAY  = 1u << 9
};

struct StrArtifact {
    std::shared_ptr<sqgi_llvm::SharedJit> shared_jit;
    LLVMOrcResourceTrackerRef rt = nullptr;
    SQObjectPtr owner_proto;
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
    if((m & SG_STR_LEN) && !check_del(ss->_string_default_delegate, _SC("len"), sq_nativeclosure_is_default_len)) return 0;
    if((m & SG_STR_FIND) && !check_del(ss->_string_default_delegate, _SC("find"), sq_nativeclosure_is_string_find)) return 0;
    if((m & SG_STR_SLICE) && !check_del(ss->_string_default_delegate, _SC("slice"), sq_nativeclosure_is_string_slice)) return 0;
    if((m & SG_STR_TOLOWER) && !check_del(ss->_string_default_delegate, _SC("tolower"), sq_nativeclosure_is_string_tolower)) return 0;
    if((m & SG_STR_TOUPPER) && !check_del(ss->_string_default_delegate, _SC("toupper"), sq_nativeclosure_is_string_toupper)) return 0;
    if((m & SG_INT_TOSTR) && !check_del(ss->_number_default_delegate, _SC("tostring"), sq_nativeclosure_is_default_tostring)) return 0;
    if((m & SG_ARR_LEN) && !check_del(ss->_array_default_delegate, _SC("len"), sq_nativeclosure_is_default_len)) return 0;
    if((m & SG_ARR_JOIN) && !check_del(ss->_array_default_delegate, _SC("join"), sq_nativeclosure_is_array_join)) return 0;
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
    enum ParamKind : uint8_t { PK_INT = 0, PK_BOOL = 1, PK_STR = 2, PK_CURSOR = 3 };
    std::vector<ParamKind> param_kinds(p->_nparameters, PK_INT);
    for(SQInteger i = 1; i < p->_nparameters; ++i) {
        SQObjectType t = sq_type(stack[i]);
        if(t == OT_INTEGER) param_kinds[i] = PK_INT;
        else if(t == OT_BOOL) param_kinds[i] = PK_BOOL;
        else if(t == OT_STRING) param_kinds[i] = PK_STR;
        else if(t == OT_ARRAY && _array(stack[i])->Size() == 1 && sq_type(_array(stack[i])->_values[0]) == OT_INTEGER)
            param_kinds[i] = PK_CURSOR;
        else return false;
    }

    SQBytecodeAnalysis analysis;
    if(!analysis.Build(p->_instructions, p->_ninstructions, p->_stacksize)) return false;

    // Discover constant string-literal arrays vs local integer arrays (NEWOBJ NOT_ARRAY + APPENDARRAY).
    // newobj_kind[ip]: 0=none, 1=lit string array (id in newobj_to_arr), 2=local int array
    std::vector<uint8_t> newobj_kind(p->_ninstructions, 0);
    std::vector<SQInteger> newobj_to_arr(p->_ninstructions, -1);
    std::vector<uint8_t> append_kind(p->_ninstructions, 0); // 1=lit str arr, 2=int arr
    std::vector<std::vector<SQJitStrView>> lit_arrays;
    {
        std::vector<SQInteger> cur_arr_ip(p->_stacksize, -1);
        std::vector<SQInteger> cur_str_lit(p->_stacksize, -1);
        for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
            if(analysis.leaders[ip]) {
                cur_arr_ip.assign(p->_stacksize, -1);
                cur_str_lit.assign(p->_stacksize, -1);
            }
            const auto &i = p->_instructions[ip];
            if(i.op == _OP_NEWOBJ) {
                if(i._arg3 != NOT_ARRAY) return false;
                cur_arr_ip[i._arg0] = ip;
                cur_str_lit[i._arg0] = -1;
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
            if(p->_instructions[ip].op == _OP_NEWOBJ && newobj_kind[ip] == 0) newobj_kind[ip] = 2;
        }
    }

    // Abstract type analysis per instruction.
    enum ValKind : uint8_t {
        VK_NONE = 0,
        VK_INT,
        VK_OPT_INT, // int >= 0 or -1 for null (result of string.find)
        VK_NULL,
        VK_STR,
        VK_LIT_ARR,
        VK_STR_VEC,
        VK_INT_ARR,
        VK_CURSOR,
        VK_PREP
    };
    struct SlotInfo {
        ValKind kind;
        SQInteger aux; // lit_arr id for VK_LIT_ARR, StrMethodKind for VK_PREP
        SlotInfo(ValKind k = VK_NONE, SQInteger a = -1) : kind(k), aux(a) {}
        bool operator==(const SlotInfo &o) const { return kind == o.kind && aux == o.aux; }
        bool operator!=(const SlotInfo &o) const { return !(*this == o); }
    };
    auto merge_slot = [](SlotInfo a, SlotInfo b, bool &ok) -> SlotInfo {
        if(a.kind == VK_NONE) return b;
        if(b.kind == VK_NONE) return a;
        if(a == b) return a;
        if((a.kind == VK_INT && b.kind == VK_OPT_INT) || (a.kind == VK_OPT_INT && b.kind == VK_INT) ||
           (a.kind == VK_OPT_INT && b.kind == VK_NULL) || (a.kind == VK_NULL && b.kind == VK_OPT_INT) ||
           (a.kind == VK_INT && b.kind == VK_NULL) || (a.kind == VK_NULL && b.kind == VK_INT)) {
            return {VK_OPT_INT, -1};
        }
        ok = false;
        return a;
    };

    std::vector<std::vector<SlotInfo>> state(p->_ninstructions);
    state[0].assign(p->_stacksize, SlotInfo{});
    for(SQInteger i = 1; i < p->_nparameters; ++i) {
        ValKind pk = param_kinds[i] == PK_STR ? VK_STR : (param_kinds[i] == PK_CURSOR ? VK_CURSOR : VK_INT);
        state[0][i] = {pk, param_kinds[i] == PK_CURSOR ? i : -1};
    }

    // Track per-call-site resolved method & receiver kind.
    std::vector<StrMethodKind> call_method(p->_ninstructions, SM_NONE);
    std::vector<SQInteger> call_lit_arr_id(p->_ninstructions, -1);
    uint32_t guard_mask = 0;
    SQObjectPtr split_key;
    SQObjectPtr array_key;
    bool has_string_feature = false;
    bool has_self_calls = false;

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

        auto lit_info = [&](SQInteger lit_idx) -> SlotInfo {
            if(lit_idx < 0 || lit_idx >= p->_nliterals) return {VK_NONE, -1};
            SQObjectType t = sq_type(p->_literals[lit_idx]);
            if(t == OT_INTEGER || t == OT_BOOL) return {VK_INT, -1};
            if(t == OT_STRING) return {VK_STR, -1};
            if(t == OT_NULL) return {VK_NULL, -1};
            return {VK_NONE, -1};
        };

        auto is_int_like = [](ValKind k) { return k == VK_INT || k == VK_OPT_INT; };
        switch(i.op) {
        case _OP_LINE:
        case _OP_JMP:
            break;
        case _OP_LOADINT:
        case _OP_LOADBOOL:
            out[i._arg0] = {VK_INT, -1};
            break;
        case _OP_LOADNULLS:
            for(SQInteger k = 0; k < i._arg1; ++k) out[i._arg0 + k] = {VK_NULL, -1};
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
            if(in[i._arg1].kind == VK_INT_ARR && i._arg0 != i._arg1) return false;
            out[i._arg0] = in[i._arg1];
            break;
        case _OP_DMOVE:
            if(in[i._arg1].kind == VK_NONE || in[i._arg1].kind == VK_PREP ||
               in[i._arg3].kind == VK_NONE || in[i._arg3].kind == VK_PREP) return false;
            if((in[i._arg1].kind == VK_INT_ARR && i._arg0 != i._arg1) ||
               (in[i._arg3].kind == VK_INT_ARR && i._arg2 != i._arg3)) return false;
            out[i._arg0] = in[i._arg1];
            out[i._arg2] = (i._arg3 == i._arg0) ? out[i._arg0] : in[i._arg3];
            break;
        case _OP_NEWOBJ:
            if(newobj_kind[ip] == 1) {
                out[i._arg0] = {VK_LIT_ARR, newobj_to_arr[ip]};
            } else if(newobj_kind[ip] == 2) {
                out[i._arg0] = {VK_INT_ARR, -1};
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
            if(!is_int_like(idx.kind)) return false;
            if(recv.kind == VK_LIT_ARR || recv.kind == VK_STR_VEC) {
                out[i._arg0] = {VK_STR, -1};
                has_string_feature = true;
            } else if(recv.kind == VK_STR || recv.kind == VK_INT_ARR || recv.kind == VK_CURSOR) {
                out[i._arg0] = {VK_INT, -1};
                has_string_feature = true;
            } else {
                return false;
            }
            break;
        }
        case _OP_GETK: {
            if(i._arg1 < 0 || i._arg1 >= p->_nliterals || sq_type(p->_literals[i._arg1]) != OT_INTEGER) return false;
            auto recv = in[i._arg2];
            if(recv.kind == VK_LIT_ARR || recv.kind == VK_STR_VEC) {
                out[i._arg0] = {VK_STR, -1};
                has_string_feature = true;
            } else if(recv.kind == VK_STR || recv.kind == VK_INT_ARR || recv.kind == VK_CURSOR) {
                out[i._arg0] = {VK_INT, -1};
                has_string_feature = true;
            } else {
                return false;
            }
            break;
        }
        case _OP_SET: {
            if((in[i._arg1].kind != VK_INT_ARR && in[i._arg1].kind != VK_CURSOR) ||
               !is_int_like(in[i._arg2].kind) || !is_int_like(in[i._arg3].kind)) return false;
            if(i._arg0 != 255) out[i._arg0] = {VK_INT, -1};
            has_string_feature = true;
            break;
        }
        case _OP_COMPARITH: {
            SQInteger selfidx = (SQInteger)(((SQUnsignedInteger)i._arg1 & 0xFFFF0000u) >> 16);
            SQInteger validx = (SQInteger)(i._arg1 & 0x0000FFFFu);
            if(selfidx < 0 || selfidx >= p->_stacksize || validx < 0 || validx >= p->_stacksize) return false;
            if(in[selfidx].kind != VK_INT_ARR || !is_int_like(in[i._arg2].kind) || !is_int_like(in[validx].kind)) return false;
            if(i._arg3 != '+' && i._arg3 != '-' && i._arg3 != '*' && i._arg3 != '/' && i._arg3 != '%') return false;
            if(i._arg0 != 255) out[i._arg0] = {VK_INT, -1};
            has_string_feature = true;
            break;
        }
        case _OP_ADD: {
            auto lhs = in[i._arg2], rhs = in[i._arg1];
            if(is_int_like(lhs.kind) && is_int_like(rhs.kind)) {
                out[i._arg0] = {VK_INT, -1};
            } else if(lhs.kind == VK_STR && (rhs.kind == VK_STR || is_int_like(rhs.kind))) {
                out[i._arg0] = {VK_STR, -1};
                has_string_feature = true;
            } else {
                return false;
            }
            break;
        }
        case _OP_SUB: case _OP_MUL: case _OP_DIV: case _OP_MOD: case _OP_BITW:
            if(!is_int_like(in[i._arg2].kind) || !is_int_like(in[i._arg1].kind)) return false;
            out[i._arg0] = {VK_INT, -1};
            break;
        case _OP_NEG: case _OP_BWNOT: case _OP_NOT:
            if(!is_int_like(in[i._arg1].kind)) return false;
            out[i._arg0] = {VK_INT, -1};
            break;
        case _OP_INCL: case _OP_PINCL:
            if(!is_int_like(in[i._arg1].kind)) return false;
            out[i._arg1] = {VK_INT, -1};
            if(i.op == _OP_PINCL && i._arg0 != 255) out[i._arg0] = {VK_INT, -1};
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
            out[i._arg0] = {VK_INT, -1};
            break;
        }
        case _OP_CMP:
            if(!is_int_like(in[i._arg2].kind) || !is_int_like(in[i._arg1].kind)) return false;
            out[i._arg0] = {VK_INT, -1};
            break;
        case _OP_JCMP:
            if(!is_int_like(in[i._arg2].kind) || !is_int_like(in[i._arg0].kind)) return false;
            break;
        case _OP_JZ:
            if(in[i._arg0].kind != VK_INT && in[i._arg0].kind != VK_OPT_INT) return false;
            break;
        case _OP_AND: case _OP_OR:
            if(in[i._arg2].kind != VK_INT) return false;
            out[i._arg0] = {VK_INT, -1};
            break;
        case _OP_PREPCALLK: {
            if(i._arg1 < 0 || i._arg1 >= p->_nliterals) return false;
            const SQObjectPtr &key = p->_literals[i._arg1];
            StrMethodKind mk = SM_NONE;
            if(i._arg2 == 0) {
                if(lit_eq_str(key, "split")) {
                    mk = SM_ROOT_SPLIT;
                    guard_mask |= SG_ROOT_SPLIT;
                    split_key = key;
                } else if(lit_eq_str(key, "array")) {
                    mk = SM_ROOT_ARRAY;
                    guard_mask |= SG_ROOT_ARRAY;
                    array_key = key;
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
                    else if(recv.kind != VK_INT_ARR && lit_eq_str(key, "join")) { mk = SM_ARR_JOIN; guard_mask |= SG_ARR_JOIN; }
                    else return false;
                } else {
                    return false;
                }
            }
            out[i._arg0] = {VK_PREP, (SQInteger)mk};
            out[i._arg3] = (i._arg2 == 0) ? SlotInfo{VK_NULL, -1} : in[i._arg2];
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
            SlotInfo res{VK_INT, -1};
            switch(mk) {
            case SM_STR_LEN:
                if(nargs != 1 || in[base].kind != VK_STR) return false;
                res = {VK_INT, -1};
                break;
            case SM_STR_FIND:
                if((nargs != 2 && nargs != 3) || in[base].kind != VK_STR || in[base + 1].kind != VK_STR ||
                   (nargs == 3 && !is_int_like(in[base + 2].kind))) return false;
                res = {VK_OPT_INT, -1};
                break;
            case SM_STR_SLICE:
                if((nargs != 2 && nargs != 3) || in[base].kind != VK_STR || !is_int_like(in[base + 1].kind) ||
                   (nargs == 3 && !is_int_like(in[base + 2].kind))) return false;
                res = {VK_STR, -1};
                break;
            case SM_STR_TOLOWER:
            case SM_STR_TOUPPER:
                if(nargs != 1 || in[base].kind != VK_STR) return false;
                res = {VK_STR, -1};
                break;
            case SM_INT_TOSTRING:
                if(nargs != 1 || in[base].kind != VK_INT) return false;
                res = {VK_STR, -1};
                break;
            case SM_ARR_LEN:
                if(nargs != 1 || (in[base].kind != VK_STR_VEC && in[base].kind != VK_LIT_ARR && in[base].kind != VK_INT_ARR)) return false;
                if(in[base].kind == VK_LIT_ARR) call_lit_arr_id[ip] = in[base].aux;
                res = {VK_INT, -1};
                break;
            case SM_ARR_JOIN:
                if((nargs != 1 && nargs != 2) || (in[base].kind != VK_STR_VEC && in[base].kind != VK_LIT_ARR) ||
                   (nargs == 2 && in[base + 1].kind != VK_STR)) return false;
                if(in[base].kind == VK_LIT_ARR) call_lit_arr_id[ip] = in[base].aux;
                res = {VK_STR, -1};
                break;
            case SM_ROOT_SPLIT:
                if((nargs != 3 && nargs != 4) || in[base + 1].kind != VK_STR || in[base + 2].kind != VK_STR ||
                   (nargs == 4 && in[base + 3].kind != VK_INT)) return false;
                res = {VK_STR_VEC, -1};
                break;
            case SM_ROOT_ARRAY:
                if((nargs != 2 && nargs != 3) || !is_int_like(in[base + 1].kind) ||
                   (nargs == 3 && !is_int_like(in[base + 2].kind))) return false;
                res = {VK_INT_ARR, -1};
                break;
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
                else { if(!is_int_like(ak)) return false; }
            }
            has_self_calls = true;
            has_string_feature = true;
            if(i._arg0 != 255) out[i._arg0] = {VK_INT, -1};
            break;
        }
        case _OP_RETURN:
            if(i._arg0 == 255) {
                bool targeted = false;
                for(SQInteger k = 0; k < p->_ninstructions; ++k) {
                    SQInteger t;
                    if(sq_bytecode_branch_target(p->_instructions[k], k, t) && t == ip) { targeted = true; break; }
                }
                if(ip > 0 && p->_instructions[ip - 1].op == _OP_RETURN && !targeted) break;
                return false;
            }
            if(in[i._arg1].kind != VK_INT) return false;
            break;
        default:
            return false;
        }

        auto merge = [&](SQInteger dest) -> bool {
            if(dest < 0 || dest >= p->_ninstructions) return true;
            if(state[dest].empty()) {
                state[dest].assign(p->_stacksize, SlotInfo{});
                for(SQInteger r = 0; r < p->_stacksize; ++r) {
                    if(analysis.live_in[dest].test(r)) state[dest][r] = out[r];
                }
                worklist.insert(dest);
                return true;
            }
            bool changed = false;
            for(SQInteger r = 0; r < p->_stacksize; ++r) {
                if(!analysis.live_in[dest].test(r)) continue;
                bool ok = true;
                SlotInfo m = merge_slot(state[dest][r], out[r], ok);
                if(!ok) return false;
                if(m != state[dest][r]) {
                    state[dest][r] = m;
                    changed = true;
                }
            }
            if(changed) worklist.insert(dest);
            return true;
        };
        if(f.fallthrough && !merge(ip + 1)) return false;
        if(f.target >= 0 && !merge(f.target)) return false;
    }

    if(!has_string_feature) return false;

    // Determine which slots ever hold VK_STR, VK_STR_VEC, or VK_INT_ARR so we allocate only needed stack buffers.
    std::vector<bool> slot_needs_str(p->_stacksize, false);
    std::vector<bool> slot_needs_vec(p->_stacksize, false);
    std::vector<bool> slot_needs_iarr(p->_stacksize, false);
    std::vector<bool> slot_needs_int(p->_stacksize, true);
    std::vector<bool> slot_mutated_str(p->_stacksize, false);
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        if(state[ip].empty()) continue;
        for(SQInteger r = 0; r < p->_stacksize; ++r) {
            auto k = state[ip][r].kind;
            if(k == VK_STR) slot_needs_str[r] = true;
            else if(k == VK_STR_VEC) slot_needs_vec[r] = true;
            else if(k == VK_INT_ARR) slot_needs_iarr[r] = true;
            else if(k == VK_INT || k == VK_OPT_INT) slot_needs_int[r] = true;
        }
        // Also check written destination slot of current instruction.
        const auto &i = p->_instructions[ip];
        if(i.op == _OP_NEWOBJ && newobj_kind[ip] == 2) slot_needs_iarr[i._arg0] = true;
        if(i.op == _OP_ADD && state[ip][i._arg2].kind == VK_STR) {
            slot_needs_str[i._arg0] = true;
            slot_mutated_str[i._arg0] = true;
        }
        if(i.op == _OP_CALL && i._arg0 != 255) {
            auto mk = call_method[ip];
            if(mk == SM_STR_SLICE || mk == SM_STR_TOLOWER || mk == SM_STR_TOUPPER ||
               mk == SM_INT_TOSTRING || mk == SM_ARR_JOIN) {
                slot_needs_str[i._arg0] = true;
                slot_mutated_str[i._arg0] = true;
            } else if(mk == SM_ROOT_SPLIT) slot_needs_vec[i._arg0] = true;
            else if(mk == SM_ROOT_ARRAY) slot_needs_iarr[i._arg0] = true;
            else slot_needs_int[i._arg0] = true;
        }
        if((i.op == _OP_GET || i.op == _OP_GETK) && i._arg0 != 255) {
            auto rk = state[ip][i.op == _OP_GETK ? i._arg2 : i._arg1].kind;
            if(rk == VK_LIT_ARR || rk == VK_STR_VEC) slot_needs_str[i._arg0] = true;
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
            if(state[ip][i._arg1].kind == VK_STR) slot_needs_str[i._arg0] = true;
            else if(state[ip][i._arg1].kind == VK_STR_VEC) slot_needs_vec[i._arg0] = true;
            else slot_needs_int[i._arg0] = true;
            if(i.op == _OP_DMOVE) {
                auto k2 = (i._arg3 == i._arg0) ? state[ip][i._arg1].kind : state[ip][i._arg3].kind;
                if(k2 == VK_STR) slot_needs_str[i._arg2] = true;
                else if(k2 == VK_STR_VEC) slot_needs_vec[i._arg2] = true;
                else slot_needs_int[i._arg2] = true;
            }
        }
        if(i.op == _OP_PREPCALLK && i._arg2 != 0) {
            if(state[ip][i._arg2].kind == VK_STR) slot_needs_str[i._arg3] = true;
            else if(state[ip][i._arg2].kind == VK_STR_VEC) slot_needs_vec[i._arg3] = true;
            else if(state[ip][i._arg2].kind == VK_INT_ARR) slot_needs_iarr[i._arg3] = true;
            else if(state[ip][i._arg2].kind == VK_INT) slot_needs_int[i._arg3] = true;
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

    std::unique_ptr<StrArtifact> artifact(new StrArtifact());
    LLVMErrorRef jit_err = LLVMErrorSuccess;
    artifact->shared_jit = sqgi_llvm::get_or_create_shared_jit(sqjit_context(p->_sharedstate), &jit_err);
    checked(jit_err);
    if(!artifact->shared_jit || !artifact->shared_jit->jit) {
        return attempt.Reject(-1, SQ_JIT_REJECT_RESOURCE, "LLVM JIT unavailable");
    }
    artifact->owner_proto = SQObjectPtr(p);
    artifact->bindings = inlined_bindings;
    artifact->lit_arrays = std::move(lit_arrays);
    artifact->split_key = split_key;
    artifact->array_key = array_key;
    artifact->guard_mask = guard_mask;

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

    // If self-recursive, compile body into internal self_fn(depth, ok_ptr, params...).
    LLVMTypeRef self_type = nullptr;
    LLVMValueRef self_fn = nullptr;
    if(has_self_calls) {
        std::vector<LLVMTypeRef> sp = {word, pointer};
        for(SQInteger idx = 1; idx < p->_nparameters; ++idx) {
            sp.push_back((param_kinds[idx] == PK_STR || param_kinds[idx] == PK_CURSOR) ? pointer : word);
        }
        self_type = LLVMFunctionType(word, sp.data(), (unsigned)sp.size(), false);
        self_fn = LLVMAddFunction(ir.module, (entry_name + "_body").c_str(), self_type);
        LLVMSetLinkage(self_fn, LLVMInternalLinkage);
    }
    LLVMValueRef active_fn = has_self_calls ? self_fn : fn;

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
    std::vector<LLVMValueRef> outer_str_allocas(p->_nparameters, nullptr);
    for(SQInteger idx = 1; idx < p->_nparameters; ++idx) {
        LLVMValueRef cell = gep_bytes(LLVMGetParam(fn, 0), (size_t)idx * sizeof(SQObjectPtr));
        if(param_kinds[idx] == PK_STR) {
            LLVMValueRef sp_ptr = LLVMBuildAlloca(b, pointer, "sp_ptr");
            LLVMValueRef sp_len = LLVMBuildAlloca(b, word, "sp_len");
            LLVMValueRef ok = helper((uintptr_t)&read_string_param, word, {LLVMGetParam(fn, 0), integer(idx), sp_ptr, sp_len});
            outer_guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "str_param_ok"));
            LLVMValueRef sb = LLVMBuildAlloca(b, strbuf_ty, "p_sb");
            helper((uintptr_t)&str_init, void_ty, {sb});
            LLVMBuildStore(b, LLVMBuildLoad2(b, pointer, sp_ptr, "p"), gep_bytes(sb, offsetof(SQJitStrBuf, ptr)));
            LLVMBuildStore(b, LLVMBuildLoad2(b, word, sp_len, "l"), gep_bytes(sb, offsetof(SQJitStrBuf, len)));
            outer_str_allocas[idx] = sb;
            outer_param_vals[idx] = sb;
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

    if(has_self_calls) {
        LLVMValueRef ok_flag = LLVMBuildAlloca(b, byte, "self_ok");
        LLVMBuildStore(b, LLVMConstInt(byte, 1, false), ok_flag);
        std::vector<LLVMValueRef> call_args = {integer(0), ok_flag};
        for(SQInteger idx = 1; idx < p->_nparameters; ++idx) call_args.push_back(outer_param_vals[idx]);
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

    // Body entry & blocks inside active_fn.
    LLVMBasicBlockRef body_entry_bb = has_self_calls ? LLVMAppendBasicBlockInContext(c, active_fn, "body_entry") : outer_entry_bb;
    LLVMBasicBlockRef cleanup_fail_bb = LLVMAppendBasicBlockInContext(c, active_fn, "guard_fail");
    std::vector<LLVMBasicBlockRef> blocks(p->_ninstructions);
    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        blocks[ip] = LLVMAppendBasicBlockInContext(c, active_fn, ("ip_" + std::to_string(ip)).c_str());
    }

    if(has_self_calls) {
        LLVMPositionBuilderAtEnd(b, body_entry_bb);
    } else {
        LLVMPositionBuilderAtEnd(b, last_outer_bb);
    }

    // Allocate slots inside active_fn.
    std::vector<LLVMValueRef> int_slots(p->_stacksize, nullptr);
    std::vector<LLVMValueRef> str_slots(p->_stacksize, nullptr);
    std::vector<LLVMValueRef> vec_slots(p->_stacksize, nullptr);
    std::vector<LLVMValueRef> iarr_slots(p->_stacksize, nullptr);
    std::vector<LLVMValueRef> cursor_slots(p->_stacksize, nullptr);
    for(SQInteger r = 0; r < p->_stacksize; ++r) {
        if(slot_needs_int[r]) {
            int_slots[r] = LLVMBuildAlloca(b, word, ("i" + std::to_string(r)).c_str());
            LLVMBuildStore(b, integer(0), int_slots[r]);
        }
        if(slot_needs_str[r]) {
            str_slots[r] = LLVMBuildAlloca(b, strbuf_ty, ("s" + std::to_string(r)).c_str());
            helper((uintptr_t)&str_init, void_ty, {str_slots[r]});
        }
        if(slot_needs_vec[r]) {
            vec_slots[r] = LLVMBuildAlloca(b, strvec_ty, ("v" + std::to_string(r)).c_str());
            helper((uintptr_t)&strvec_init, void_ty, {vec_slots[r]});
        }
        if(slot_needs_iarr[r]) {
            iarr_slots[r] = LLVMBuildAlloca(b, numvec_ty, ("a" + std::to_string(r)).c_str());
            helper((uintptr_t)&vector_init, void_ty, {iarr_slots[r]});
        }
        cursor_slots[r] = LLVMBuildAlloca(b, pointer, ("c" + std::to_string(r)).c_str());
    }
    // Scratch SQJitStrBuf for default join separator ",".
    LLVMValueRef comma_sep_slot = LLVMBuildAlloca(b, strbuf_ty, "comma_sep");
    helper((uintptr_t)&str_init, void_ty, {comma_sep_slot});
    {
        static const char comma_lit[] = ",";
        LLVMBuildStore(b, ptr_const((uintptr_t)comma_lit), gep_bytes(comma_sep_slot, offsetof(SQJitStrBuf, ptr)));
        LLVMBuildStore(b, integer(1), gep_bytes(comma_sep_slot, offsetof(SQJitStrBuf, len)));
    }

    auto emit_cleanup = [&]() {
        for(SQInteger r = 0; r < p->_stacksize; ++r) {
            if(str_slots[r]) helper((uintptr_t)&str_destroy, void_ty, {str_slots[r]});
            if(vec_slots[r]) helper((uintptr_t)&strvec_destroy, void_ty, {vec_slots[r]});
            if(iarr_slots[r]) helper((uintptr_t)&vector_destroy, void_ty, {iarr_slots[r]});
        }
    };

    auto guard = [&](LLVMValueRef cond) {
        LLVMBasicBlockRef cont = LLVMAppendBasicBlockInContext(c, active_fn, "ok");
        LLVMBuildCondBr(b, cond, cont, cleanup_fail_bb);
        LLVMPositionBuilderAtEnd(b, cont);
    };

    if(has_self_calls) {
        guard(LLVMBuildICmp(b, LLVMIntSLT, LLVMGetParam(self_fn, 0), integer(512), "depth_ok"));
    }

    // Bind parameters into local slots inside active_fn.
    for(SQInteger idx = 1; idx < p->_nparameters; ++idx) {
        LLVMValueRef pv = has_self_calls ? LLVMGetParam(self_fn, (unsigned)(idx + 1)) : outer_param_vals[idx];
        if(param_kinds[idx] == PK_STR) {
            if(str_slots[idx]) {
                LLVMValueRef sp = LLVMBuildLoad2(b, pointer, gep_bytes(pv, offsetof(SQJitStrBuf, ptr)), "pp");
                LLVMValueRef sl = LLVMBuildLoad2(b, word, gep_bytes(pv, offsetof(SQJitStrBuf, len)), "pl");
                LLVMBuildStore(b, sp, gep_bytes(str_slots[idx], offsetof(SQJitStrBuf, ptr)));
                LLVMBuildStore(b, sl, gep_bytes(str_slots[idx], offsetof(SQJitStrBuf, len)));
            }
        } else if(param_kinds[idx] == PK_CURSOR) {
            LLVMBuildStore(b, pv, cursor_slots[idx]);
        } else {
            if(int_slots[idx]) LLVMBuildStore(b, pv, int_slots[idx]);
        }
    }
    LLVMBuildBr(b, blocks[0]);

    // Guard fail block.
    LLVMPositionBuilderAtEnd(b, cleanup_fail_bb);
    emit_cleanup();
    if(has_self_calls) {
        LLVMBuildStore(b, LLVMConstInt(byte, 0, false), LLVMGetParam(self_fn, 1));
        LLVMBuildRet(b, integer(0));
    } else {
        LLVMBuildRet(b, integer(SQ_JIT_NATIVE_GUARD_FAILED));
    }

    auto load_int = [&](SQInteger r) { return LLVMBuildLoad2(b, word, int_slots[r], "li"); };
    auto load_nonnull_int = [&](SQInteger r, ValKind k) {
        LLVMValueRef v = load_int(r);
        if(k == VK_OPT_INT) guard(LLVMBuildICmp(b, LLVMIntSGE, v, integer(0), "not_null"));
        return v;
    };
    auto store_int = [&](SQInteger r, LLVMValueRef v) { LLVMBuildStore(b, v, int_slots[r]); };
    auto store_str_lit = [&](SQInteger r, SQInteger lit_idx) {
        SQString *s = _string(p->_literals[lit_idx]);
        LLVMBuildStore(b, ptr_const((uintptr_t)s->_val), gep_bytes(str_slots[r], offsetof(SQJitStrBuf, ptr)));
        LLVMBuildStore(b, integer(s->_len), gep_bytes(str_slots[r], offsetof(SQJitStrBuf, len)));
    };
    auto lit_int = [&](SQInteger lit_idx) -> LLVMValueRef {
        const auto &o = p->_literals[lit_idx];
        return integer(sq_type(o) == OT_NULL ? -1 : _integer(o));
    };
    auto cmp_int = [&](SQInteger op, LLVMValueRef left, LLVMValueRef right) -> LLVMValueRef {
        LLVMIntPredicate pred = op == CMP_G ? LLVMIntSGT : op == CMP_GE ? LLVMIntSGE :
                                op == CMP_L ? LLVMIntSLT : LLVMIntSLE;
        return LLVMBuildICmp(b, pred, left, right, "cmp");
    };

    for(SQInteger ip = 0; ip < p->_ninstructions; ++ip) {
        LLVMPositionBuilderAtEnd(b, blocks[ip]);
        if(state[ip].empty()) {
            LLVMBuildUnreachable(b);
            continue;
        }
        const auto &in = state[ip];
        const auto &i = p->_instructions[ip];
        bool terminal = false;

        auto is_int_like = [](ValKind k) { return k == VK_INT || k == VK_OPT_INT; };
        switch(i.op) {
        case _OP_LINE:
            break;
        case _OP_NEWOBJ:
            if(newobj_kind[ip] == 2) {
                LLVMBuildStore(b, integer(0), gep_bytes(iarr_slots[i._arg0], offsetof(NumericVector, size)));
            }
            break;
        case _OP_APPENDARRAY:
            if(append_kind[ip] == 2) {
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
            if(sq_type(p->_literals[i._arg1]) == OT_STRING) store_str_lit(i._arg0, i._arg1);
            else if(int_slots[i._arg0]) store_int(i._arg0, lit_int(i._arg1));
            break;
        case _OP_DLOAD:
            if(sq_type(p->_literals[i._arg1]) == OT_STRING) store_str_lit(i._arg0, i._arg1);
            else if(int_slots[i._arg0]) store_int(i._arg0, lit_int(i._arg1));
            if(sq_type(p->_literals[i._arg3]) == OT_STRING) store_str_lit(i._arg2, i._arg3);
            else if(int_slots[i._arg2]) store_int(i._arg2, lit_int(i._arg3));
            break;
        case _OP_MOVE:
        case _OP_DMOVE: {
            auto emit_mv = [&](SQInteger dst, SQInteger src, ValKind k) {
                if(k == VK_STR) {
                    if(!slot_mutated_str[src]) {
                        LLVMValueRef sp = LLVMBuildLoad2(b, pointer, gep_bytes(str_slots[src], offsetof(SQJitStrBuf, ptr)), "mp");
                        LLVMValueRef sl = LLVMBuildLoad2(b, word, gep_bytes(str_slots[src], offsetof(SQJitStrBuf, len)), "ml");
                        LLVMBuildStore(b, sp, gep_bytes(str_slots[dst], offsetof(SQJitStrBuf, ptr)));
                        LLVMBuildStore(b, sl, gep_bytes(str_slots[dst], offsetof(SQJitStrBuf, len)));
                    } else {
                        LLVMValueRef ok = helper((uintptr_t)&str_move, word, {str_slots[dst], str_slots[src]});
                        guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "mv_ok"));
                    }
                } else if(k == VK_INT || k == VK_OPT_INT) {
                    store_int(dst, load_int(src));
                } else if(k == VK_CURSOR) {
                    LLVMBuildStore(b, LLVMBuildLoad2(b, pointer, cursor_slots[src], "cmv"), cursor_slots[dst]);
                }
            };
            emit_mv(i._arg0, i._arg1, in[i._arg1].kind);
            if(i.op == _OP_DMOVE) {
                ValKind k2 = (i._arg3 == i._arg0) ? in[i._arg1].kind : in[i._arg3].kind;
                emit_mv(i._arg2, i._arg3, k2);
            }
            break;
        }
        case _OP_GET:
        case _OP_GETK: {
            SQInteger recv_reg = (i.op == _OP_GETK) ? i._arg2 : i._arg1;
            auto recv = in[recv_reg];
            LLVMValueRef idx = (i.op == _OP_GETK) ? integer(_integer(p->_literals[i._arg1])) : load_nonnull_int(i._arg2, in[i._arg2].kind);
            if(recv.kind == VK_LIT_ARR) {
                const auto &arr = artifact->lit_arrays[recv.aux];
                SQInteger count = (SQInteger)arr.size();
                guard(LLVMBuildICmp(b, LLVMIntULT, idx, integer(count), "arr_idx_ok"));
                LLVMValueRef base = ptr_const((uintptr_t)arr.data());
                LLVMValueRef off = LLVMBuildMul(b, idx, integer(sizeof(SQJitStrView)), "off");
                LLVMValueRef elem = LLVMBuildInBoundsGEP2(b, byte, base, &off, 1, "elem");
                LLVMValueRef ep = LLVMBuildLoad2(b, pointer, gep_bytes(elem, offsetof(SQJitStrView, ptr)), "ep");
                LLVMValueRef el = LLVMBuildLoad2(b, word, gep_bytes(elem, offsetof(SQJitStrView, len)), "el");
                LLVMBuildStore(b, ep, gep_bytes(str_slots[i._arg0], offsetof(SQJitStrBuf, ptr)));
                LLVMBuildStore(b, el, gep_bytes(str_slots[i._arg0], offsetof(SQJitStrBuf, len)));
            } else if(recv.kind == VK_STR_VEC) {
                LLVMValueRef vlen = LLVMBuildLoad2(b, word, gep_bytes(vec_slots[recv_reg], offsetof(SQJitStrVec, len)), "vlen");
                guard(LLVMBuildICmp(b, LLVMIntULT, idx, vlen, "vec_idx_ok"));
                LLVMValueRef items = LLVMBuildLoad2(b, pointer, gep_bytes(vec_slots[recv_reg], offsetof(SQJitStrVec, items)), "items");
                LLVMValueRef off = LLVMBuildMul(b, idx, integer(sizeof(SQJitStrView)), "off");
                LLVMValueRef elem = LLVMBuildInBoundsGEP2(b, byte, items, &off, 1, "elem");
                LLVMValueRef ep = LLVMBuildLoad2(b, pointer, gep_bytes(elem, offsetof(SQJitStrView, ptr)), "ep");
                LLVMValueRef el = LLVMBuildLoad2(b, word, gep_bytes(elem, offsetof(SQJitStrView, len)), "el");
                LLVMBuildStore(b, ep, gep_bytes(str_slots[i._arg0], offsetof(SQJitStrBuf, ptr)));
                LLVMBuildStore(b, el, gep_bytes(str_slots[i._arg0], offsetof(SQJitStrBuf, len)));
            } else if(recv.kind == VK_INT_ARR) {
                LLVMValueRef sz = LLVMBuildLoad2(b, word, gep_bytes(iarr_slots[recv_reg], offsetof(NumericVector, size)), "isz");
                guard(LLVMBuildICmp(b, LLVMIntULT, idx, sz, "iarr_idx_ok"));
                LLVMValueRef data = LLVMBuildLoad2(b, pointer, gep_bytes(iarr_slots[recv_reg], offsetof(NumericVector, data)), "idata");
                LLVMValueRef cell = LLVMBuildInBoundsGEP2(b, word, data, &idx, 1, "icell");
                store_int(i._arg0, LLVMBuildLoad2(b, word, cell, "ival"));
            } else if(recv.kind == VK_CURSOR) {
                guard(LLVMBuildICmp(b, LLVMIntEQ, idx, integer(0), "cur_idx_ok"));
                LLVMValueRef cp = LLVMBuildLoad2(b, pointer, cursor_slots[recv_reg], "cp");
                store_int(i._arg0, LLVMBuildLoad2(b, word, cp, "cval"));
            } else { // VK_STR
                LLVMValueRef slen = LLVMBuildLoad2(b, word, gep_bytes(str_slots[recv_reg], offsetof(SQJitStrBuf, len)), "slen");
                LLVMValueRef is_neg = LLVMBuildICmp(b, LLVMIntSLT, idx, integer(0), "neg");
                LLVMValueRef wrapped = LLVMBuildAdd(b, idx, slen, "wrapped");
                LLVMValueRef eff = LLVMBuildSelect(b, is_neg, wrapped, idx, "eff");
                guard(LLVMBuildICmp(b, LLVMIntULT, eff, slen, "str_idx_ok"));
                LLVMValueRef sp = LLVMBuildLoad2(b, pointer, gep_bytes(str_slots[recv_reg], offsetof(SQJitStrBuf, ptr)), "sp");
                LLVMValueRef ch_ptr = LLVMBuildInBoundsGEP2(b, byte, sp, &eff, 1, "chp");
                LLVMValueRef ch = LLVMBuildZExt(b, LLVMBuildLoad2(b, byte, ch_ptr, "ch"), word, "ch64");
                store_int(i._arg0, ch);
            }
            break;
        }
        case _OP_SET: {
            LLVMValueRef idx = load_nonnull_int(i._arg2, in[i._arg2].kind);
            LLVMValueRef val = load_nonnull_int(i._arg3, in[i._arg3].kind);
            if(in[i._arg1].kind == VK_CURSOR) {
                guard(LLVMBuildICmp(b, LLVMIntEQ, idx, integer(0), "cur_set_ok"));
                LLVMValueRef cp = LLVMBuildLoad2(b, pointer, cursor_slots[i._arg1], "cp");
                LLVMBuildStore(b, val, cp);
            } else {
                LLVMValueRef vec = iarr_slots[i._arg1];
                LLVMValueRef sz = LLVMBuildLoad2(b, word, gep_bytes(vec, offsetof(NumericVector, size)), "ssz");
                guard(LLVMBuildICmp(b, LLVMIntULT, idx, sz, "set_idx_ok"));
                LLVMValueRef data = LLVMBuildLoad2(b, pointer, gep_bytes(vec, offsetof(NumericVector, data)), "sdata");
                LLVMValueRef cell = LLVMBuildInBoundsGEP2(b, word, data, &idx, 1, "scell");
                LLVMBuildStore(b, val, cell);
            }
            if(i._arg0 != 255) store_int(i._arg0, val);
            break;
        }
        case _OP_COMPARITH: {
            SQInteger selfidx = (SQInteger)(((SQUnsignedInteger)i._arg1 & 0xFFFF0000u) >> 16);
            SQInteger validx = (SQInteger)(i._arg1 & 0x0000FFFFu);
            LLVMValueRef idx = load_nonnull_int(i._arg2, in[i._arg2].kind);
            LLVMValueRef rhs = load_nonnull_int(validx, in[validx].kind);
            LLVMValueRef vec = iarr_slots[selfidx];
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
            LLVMValueRef left = load_int(i._arg2), right = load_int(i._arg1);
            guard(LLVMBuildICmp(b, LLVMIntNE, right, integer(0), "nonzero"));
            LLVMValueRef ov = LLVMBuildAnd(b,
                LLVMBuildICmp(b, LLVMIntEQ, left, integer(INT64_MIN), "min"),
                LLVMBuildICmp(b, LLVMIntEQ, right, integer(-1), "m1"), "ov");
            guard(LLVMBuildNot(b, ov, "safe_div"));
            store_int(i._arg0, i.op == _OP_DIV ? LLVMBuildSDiv(b, left, right, "div") : LLVMBuildSRem(b, left, right, "rem"));
            break;
        }
        case _OP_BITW: {
            LLVMValueRef left = load_int(i._arg2), right = load_int(i._arg1);
            LLVMValueRef v;
            if(i._arg3 == BW_AND) v = LLVMBuildAnd(b, left, right, "band");
            else if(i._arg3 == BW_OR) v = LLVMBuildOr(b, left, right, "bor");
            else if(i._arg3 == BW_XOR) v = LLVMBuildXor(b, left, right, "bxor");
            else {
                guard(LLVMBuildICmp(b, LLVMIntULT, right, integer(64), "sh_ok"));
                if(i._arg3 == BW_SHIFTL) v = LLVMBuildShl(b, left, right, "shl");
                else if(i._arg3 == BW_SHIFTR) v = LLVMBuildAShr(b, left, right, "ashr");
                else v = LLVMBuildLShr(b, left, right, "lshr");
            }
            store_int(i._arg0, v);
            break;
        }
        case _OP_NEG:
            store_int(i._arg0, LLVMBuildNeg(b, load_int(i._arg1), "neg"));
            break;
        case _OP_BWNOT:
            store_int(i._arg0, LLVMBuildNot(b, load_int(i._arg1), "bwnot"));
            break;
        case _OP_NOT:
            store_int(i._arg0, LLVMBuildZExt(b, LLVMBuildICmp(b, LLVMIntEQ, load_int(i._arg1), integer(0), "iz"), word, "lnot"));
            break;
        case _OP_INCL: case _OP_PINCL: {
            LLVMValueRef old = load_int(i._arg1);
            if(i.op == _OP_PINCL && i._arg0 != 255) store_int(i._arg0, old);
            store_int(i._arg1, LLVMBuildAdd(b, old, integer((signed char)i._arg3), "inc"));
            break;
        }
        case _OP_EQ: case _OP_NE: {
            auto lhs = in[i._arg2];
            LLVMValueRef eq = nullptr;
            if(lhs.kind == VK_STR) {
                if(i._arg3) {
                    SQString *s = _string(p->_literals[i._arg1]);
                    LLVMValueRef r = helper((uintptr_t)&str_eq_lit, word, {str_slots[i._arg2], ptr_const((uintptr_t)s->_val), integer(s->_len)});
                    eq = LLVMBuildICmp(b, i.op == _OP_EQ ? LLVMIntNE : LLVMIntEQ, r, integer(0), "seq");
                } else {
                    LLVMValueRef r = helper((uintptr_t)&str_eq, word, {str_slots[i._arg2], str_slots[i._arg1]});
                    eq = LLVMBuildICmp(b, i.op == _OP_EQ ? LLVMIntNE : LLVMIntEQ, r, integer(0), "seq");
                }
            } else {
                LLVMValueRef lv = (lhs.kind == VK_NULL) ? integer(-1) : load_int(i._arg2);
                LLVMValueRef rv = i._arg3 ? lit_int(i._arg1) : (in[i._arg1].kind == VK_NULL ? integer(-1) : load_int(i._arg1));
                eq = LLVMBuildICmp(b, i.op == _OP_EQ ? LLVMIntEQ : LLVMIntNE, lv, rv, "ieq");
            }
            store_int(i._arg0, LLVMBuildZExt(b, eq, word, "bool"));
            break;
        }
        case _OP_CMP:
            store_int(i._arg0, LLVMBuildZExt(b, cmp_int(i._arg3, load_int(i._arg2), load_int(i._arg1)), word, "cmpb"));
            break;
        case _OP_JCMP:
            LLVMBuildCondBr(b, cmp_int(i._arg3, load_int(i._arg2), load_int(i._arg0)), blocks[ip + 1], blocks[ip + 1 + i._arg1]);
            terminal = true;
            break;
        case _OP_JZ: {
            LLVMValueRef cond = (in[i._arg0].kind == VK_OPT_INT)
                ? LLVMBuildICmp(b, LLVMIntSGE, load_int(i._arg0), integer(0), "opt_truth")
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
                    if(!slot_mutated_str[i._arg2]) {
                        LLVMValueRef sp = LLVMBuildLoad2(b, pointer, gep_bytes(str_slots[i._arg2], offsetof(SQJitStrBuf, ptr)), "pp");
                        LLVMValueRef sl = LLVMBuildLoad2(b, word, gep_bytes(str_slots[i._arg2], offsetof(SQJitStrBuf, len)), "pl");
                        LLVMBuildStore(b, sp, gep_bytes(str_slots[i._arg3], offsetof(SQJitStrBuf, ptr)));
                        LLVMBuildStore(b, sl, gep_bytes(str_slots[i._arg3], offsetof(SQJitStrBuf, len)));
                    } else {
                        LLVMValueRef ok = helper((uintptr_t)&str_move, word, {str_slots[i._arg3], str_slots[i._arg2]});
                        guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "prep_mv"));
                    }
                } else if(k == VK_INT) {
                    store_int(i._arg3, load_int(i._arg2));
                } else if(k == VK_STR_VEC && i._arg3 != i._arg2) {
                    // Alias pointer copy? For STR_VEC, PREPCALLK copies receiver into arg3;
                    // we track its slot via vec_slots, so point directly by moving or copying.
                    // Actually, copy the SQJitStrVec struct view directly? Even simpler:
                    // look up the receiver slot by copying items/len into vec_slots[i._arg3] as a view!
                    LLVMValueRef items = LLVMBuildLoad2(b, pointer, gep_bytes(vec_slots[i._arg2], offsetof(SQJitStrVec, items)), "vi");
                    LLVMValueRef vlen = LLVMBuildLoad2(b, word, gep_bytes(vec_slots[i._arg2], offsetof(SQJitStrVec, len)), "vl");
                    LLVMBuildStore(b, items, gep_bytes(vec_slots[i._arg3], offsetof(SQJitStrVec, items)));
                    LLVMBuildStore(b, vlen, gep_bytes(vec_slots[i._arg3], offsetof(SQJitStrVec, len)));
                } else if(k == VK_INT_ARR && i._arg3 != i._arg2) {
                    LLVMValueRef data = LLVMBuildLoad2(b, pointer, gep_bytes(iarr_slots[i._arg2], offsetof(NumericVector, data)), "ad");
                    LLVMValueRef sz = LLVMBuildLoad2(b, word, gep_bytes(iarr_slots[i._arg2], offsetof(NumericVector, size)), "as");
                    LLVMBuildStore(b, data, gep_bytes(iarr_slots[i._arg3], offsetof(NumericVector, data)));
                    LLVMBuildStore(b, sz, gep_bytes(iarr_slots[i._arg3], offsetof(NumericVector, size)));
                }
            }
            break;
        case _OP_CALL: {
            StrMethodKind mk = call_method[ip];
            SQInteger base = i._arg2;
            SQInteger nargs = i._arg3;
            switch(mk) {
            case SM_STR_LEN:
                if(i._arg0 != 255) {
                    LLVMValueRef slen = LLVMBuildLoad2(b, word, gep_bytes(str_slots[base], offsetof(SQJitStrBuf, len)), "slen");
                    store_int(i._arg0, slen);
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
                    if(call_lit_arr_id[ip] >= 0) {
                        store_int(i._arg0, integer((SQInteger)artifact->lit_arrays[call_lit_arr_id[ip]].size()));
                    } else if(in[base].kind == VK_INT_ARR) {
                        LLVMValueRef isz = LLVMBuildLoad2(b, word, gep_bytes(iarr_slots[base], offsetof(NumericVector, size)), "isz");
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
                    if(call_lit_arr_id[ip] >= 0) {
                        const auto &arr = artifact->lit_arrays[call_lit_arr_id[ip]];
                        ok = helper((uintptr_t)&lit_arr_join, word, {str_slots[i._arg0], ptr_const((uintptr_t)arr.data()), integer((SQInteger)arr.size()), sep});
                    } else {
                        ok = helper((uintptr_t)&strvec_join, word, {str_slots[i._arg0], vec_slots[base], sep});
                    }
                    guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "join_ok"));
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
                LLVMValueRef fill = (nargs == 3) ? load_nonnull_int(base + 2, in[base + 2].kind) : integer(0);
                LLVMValueRef dst = (i._arg0 != 255) ? iarr_slots[i._arg0] : iarr_slots[base];
                LLVMValueRef ok = helper((uintptr_t)&vector_init_fill, word, {dst, cnt, fill});
                guard(LLVMBuildICmp(b, LLVMIntNE, ok, integer(0), "arr_ok"));
                break;
            }
            default:
                return false;
            }
            break;
        }
        case SQJIT_OP_SELF_CALL: {
            std::vector<LLVMValueRef> sargs = {
                LLVMBuildAdd(b, LLVMGetParam(self_fn, 0), integer(1), "next_depth"),
                LLVMGetParam(self_fn, 1)
            };
            for(SQInteger n = 1; n < p->_nparameters; ++n) {
                SQInteger arg_reg = i._arg1 + n;
                if(param_kinds[n] == PK_STR) sargs.push_back(str_slots[arg_reg]);
                else if(param_kinds[n] == PK_CURSOR) sargs.push_back(LLVMBuildLoad2(b, pointer, cursor_slots[arg_reg], "cp_arg"));
                else sargs.push_back(load_nonnull_int(arg_reg, in[arg_reg].kind));
            }
            LLVMValueRef res = LLVMBuildCall2(b, self_type, self_fn, sargs.data(), (unsigned)sargs.size(), "sc");
            guard(LLVMBuildICmp(b, LLVMIntNE, LLVMBuildLoad2(b, byte, LLVMGetParam(self_fn, 1), "sc_ok"), LLVMConstInt(byte, 0, false), "sc_ok_b"));
            if(i._arg3) {
                emit_cleanup();
                LLVMBuildRet(b, res);
                terminal = true;
            } else if(i._arg0 != 255) {
                store_int(i._arg0, res);
            }
            break;
        }
        case _OP_RETURN: {
            if(i._arg0 == 255) {
                LLVMBuildUnreachable(b);
                terminal = true;
                break;
            }
            LLVMValueRef ret_val = load_int(i._arg1);
            emit_cleanup();
            if(has_self_calls) {
                LLVMBuildRet(b, ret_val);
            } else {
                for(SQInteger idx = 1; idx < p->_nparameters; ++idx) {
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
