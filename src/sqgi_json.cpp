/* sqgi_json.cpp — first-class JSON parse/stringify for Squirrel.
 *
 * Bounded SSE2/NEON/scalar scans, locale-independent numeric conversion,
 * inline stack-backed buffers, direct SQObjectPtr construction, and
 * parser-local key caching. Container and callback values stay rooted on
 * the Squirrel stack; no intermediate DOM is built.
 */

#include "sqpcheader.h"
#include "sqvm.h"
#include "sqarray.h"
#include "sqtable.h"
#include "sqstring.h"
#include "sqgi_json.h"
#include "sqgi_json_scan.h"
#include "sqgi_json_numbers.h"
#include <stdint.h>

#include <glib.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>
#include <errno.h>

#define SQGI_JSON_MAX_DEPTH 128

#if defined(__GNUC__) || defined(__clang__)
#define SQGI_JSON_UNLIKELY(x) __builtin_expect(!!(x), 0)
#define SQGI_JSON_LIKELY(x)   __builtin_expect(!!(x), 1)
#else
#define SQGI_JSON_UNLIKELY(x) (x)
#define SQGI_JSON_LIKELY(x)   (x)
#endif

/* ─── Fast inline buffer (no GLib PLT calls per token) ─────────────────── */

struct JsonBuf {
    char  *data;
    size_t len;
    size_t cap;
    char   inline_buf[1024];

    JsonBuf() : data(inline_buf), len(0), cap(sizeof(inline_buf)) {}
    ~JsonBuf() { if (data != inline_buf) free(data); }

    inline void clear() { len = 0; }

    void grow(size_t need) {
        size_t ncap = cap * 2;
        while (ncap < need) ncap *= 2;
        char *nd;
        if (data == inline_buf) {
            nd = (char *)malloc(ncap);
            if (len) memcpy(nd, inline_buf, len);
        } else {
            nd = (char *)realloc(data, ncap);
        }
        data = nd;
        cap = ncap;
    }

    inline void reserve_more(size_t extra) {
        if (SQGI_JSON_UNLIKELY(len + extra > cap)) grow(len + extra);
    }

    inline void push_c(char c) {
        reserve_more(1);
        data[len++] = c;
    }

    inline void append(const char *s, size_t n) {
        reserve_more(n);
        if (n) { memcpy(data + len, s, n); len += n; }
    }

    inline void append_spaces(size_t n) {
        reserve_more(n);
        if (n) { memset(data + len, ' ', n); len += n; }
    }
};

/* ─── Parser ───────────────────────────────────────────────────────────── */

#define SQGI_JSON_KEY_CACHE_SIZE 64

static inline unsigned sqgi_json_ctz64(uint64_t mask)
{
#if defined(_MSC_VER) && defined(_M_X64)
    unsigned long idx = 0;
    _BitScanForward64(&idx, mask);
    return (unsigned)idx;
#elif defined(__GNUC__) || defined(__clang__)
    return (unsigned)__builtin_ctzll(mask);
#else
    unsigned idx = 0;
    while ((mask & 1u) == 0) { mask >>= 1; idx++; }
    return idx;
#endif
}

/* Exact powers of 10 in IEEE 754 binary64 (10^0 .. 10^22). */
static const double kJsonPow10[23] = {
    1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,
    1e8,  1e9,  1e10, 1e11, 1e12, 1e13, 1e14, 1e15,
    1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22
};

typedef struct JsonParser {
    HSQUIRRELVM    v;
    SQSharedState *ss;
    const char    *src;
    gsize          len;
    gsize          pos;
    int            depth;
    /* Set by failure paths; sq_throwerror is called by the outer entry. */
    char           err[256];
    JsonBuf        scratch;
    /* Bitmask-guarded direct-mapped caches: zero-cost init & teardown.
     * Keys stay alive in parsed SQTables until sq_fn_json_parse returns.
     * Short string values are refcounted and only cached for larger inputs. */
    uint64_t       key_cache_mask;
    uint64_t       val_cache_mask;
    SQString      *key_cache[SQGI_JSON_KEY_CACHE_SIZE];
    SQString      *val_cache[SQGI_JSON_KEY_CACHE_SIZE];

    JsonParser()
        : v(NULL), ss(NULL), src(NULL), len(0), pos(0), depth(0),
          key_cache_mask(0), val_cache_mask(0) {
        err[0] = '\0';
    }
    ~JsonParser() {
        uint64_t m = val_cache_mask;
        while (m) {
            unsigned idx = sqgi_json_ctz64(m);
            m &= m - 1;
            SQString *s = val_cache[idx];
            if (--s->_uiRef == 0) s->Release();
        }
    }
} JsonParser;

static void set_err(JsonParser *p, const char *fmt, ...) G_GNUC_PRINTF(2, 3);
static void set_err(JsonParser *p, const char *fmt, ...)
{
    if (p->err[0]) return; /* keep first error */
    va_list ap;
    va_start(ap, fmt);
    g_vsnprintf(p->err, sizeof(p->err), fmt, ap);
    va_end(ap);
}

static void compute_line_col(const char *src, gsize pos, int *line, int *col)
{
    *line = 1; *col = 1;
    for (gsize i = 0; i < pos; i++) {
        if (src[i] == '\n') { (*line)++; *col = 1; }
        else (*col)++;
    }
}

static inline void skip_ws(JsonParser *p)
{
    if (p->pos < p->len && (unsigned char)p->src[p->pos] <= ' ')
        p->pos += sqgi_json_space_span(p->src + p->pos, p->len - p->pos);
}

static inline int peek(JsonParser *p) {
    return (p->pos < p->len) ? (unsigned char)p->src[p->pos] : -1;
}

static inline unsigned key_cache_slot(const char *s, size_t n)
{
    uint32_t h = (uint32_t)n * 2654435761u;
    if (n > 0) {
        h ^= (unsigned char)s[0];
        h ^= ((uint32_t)(unsigned char)s[n - 1] << 8);
        h ^= ((uint32_t)(unsigned char)s[n >> 1] << 16);
    }
    return (h ^ (h >> 16)) & (SQGI_JSON_KEY_CACHE_SIZE - 1);
}

static inline void make_string_obj(JsonParser *p, const char *s, size_t n, bool is_key, SQObjectPtr &out)
{
    if (n == 0) {
        out = p->ss->GetEmptyString();
        return;
    }
    if (n == 1 && (unsigned char)s[0] < 128) {
        out = p->ss->GetAsciiCharString((unsigned char)s[0]);
        return;
    }
    if (is_key) {
        unsigned slot = key_cache_slot(s, n);
        uint64_t bit = UINT64_C(1) << slot;
        if (p->key_cache_mask & bit) {
            SQString *cs = p->key_cache[slot];
            if ((size_t)cs->_len == n && memcmp(cs->_val, s, n) == 0) {
                out = cs;
                return;
            }
        }
        SQString *interned = SQString::Create(p->ss, s, (SQInteger)n);
        p->key_cache[slot] = interned;
        p->key_cache_mask |= bit;
        out = interned;
        return;
    }
    if (n <= 24 && p->len >= 512) {
        unsigned slot = key_cache_slot(s, n);
        uint64_t bit = UINT64_C(1) << slot;
        if (p->val_cache_mask & bit) {
            SQString *cs = p->val_cache[slot];
            if ((size_t)cs->_len == n && memcmp(cs->_val, s, n) == 0) {
                out = cs;
                return;
            }
            if (--cs->_uiRef == 0) cs->Release();
        }
        SQString *str = SQString::CreateUninterned(p->ss, (SQInteger)n, (SQInteger)n);
        memcpy(str->_val, s, n);
        str->_uiRef++;
        p->val_cache[slot] = str;
        p->val_cache_mask |= bit;
        out = str;
        return;
    }
    SQString *str = SQString::CreateUninterned(p->ss, (SQInteger)n, (SQInteger)n);
    memcpy(str->_val, s, n);
    out = str;
}

static int parse_value_into(JsonParser *p, SQObjectPtr &out);
static int parse_value_no_ws(JsonParser *p, SQObjectPtr &out);

/* Decode a \uXXXX escape into the codepoint cp. Advances p->pos past the
 * 4 hex digits. Returns FALSE on bad input. */
static inline gboolean parse_hex4(JsonParser *p, guint32 *cp)
{
    if (p->pos + 4 > p->len) return FALSE;
    guint32 r = 0;
    const char *s = p->src + p->pos;
    for (int i = 0; i < 4; i++) {
        unsigned char c = (unsigned char)s[i];
        r <<= 4;
        if      (c >= '0' && c <= '9') r |= (guint32)(c - '0');
        else if (c >= 'a' && c <= 'f') r |= (guint32)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') r |= (guint32)(c - 'A' + 10);
        else return FALSE;
    }
    p->pos += 4;
    *cp = r;
    return TRUE;
}

static inline void emit_utf8(JsonBuf &out, guint32 cp)
{
    out.reserve_more(4);
    char *d = out.data + out.len;
    if (cp < 0x80) {
        d[0] = (char)cp;
        out.len += 1;
    } else if (cp < 0x800) {
        d[0] = (char)(0xC0 | (cp >> 6));
        d[1] = (char)(0x80 | (cp & 0x3F));
        out.len += 2;
    } else if (cp < 0x10000) {
        d[0] = (char)(0xE0 | (cp >> 12));
        d[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        d[2] = (char)(0x80 | (cp & 0x3F));
        out.len += 3;
    } else {
        d[0] = (char)(0xF0 | (cp >> 18));
        d[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        d[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        d[3] = (char)(0x80 | (cp & 0x3F));
        out.len += 4;
    }
}

/* Parses a JSON string literal into `out`. Returns 0 on success, -1 on error. */
static int parse_string_into(JsonParser *p, bool is_key, SQObjectPtr &out)
{
    if (SQGI_JSON_UNLIKELY(peek(p) != '"')) { set_err(p, "expected string"); return -1; }
    p->pos++;
    /* Most keys and strings need no decoding or temporary allocation. */
    gsize start = p->pos;
    p->pos += sqgi_json_plain_span(p->src + p->pos, p->len - p->pos);
    if (SQGI_JSON_LIKELY(p->pos < p->len && p->src[p->pos] == '"')) {
        make_string_obj(p, p->src + start, (size_t)(p->pos - start), is_key, out);
        p->pos++;
        return 0;
    }
    JsonBuf &buf = p->scratch;
    buf.clear();
    buf.append(p->src + start, (size_t)(p->pos - start));
    while (p->pos < p->len) {
        unsigned char c = (unsigned char)p->src[p->pos++];
        if (c == '"') {
            make_string_obj(p, buf.data, buf.len, is_key, out);
            return 0;
        }
        if (c == '\\') {
            if (p->pos >= p->len) break;
            char esc = p->src[p->pos++];
            switch (esc) {
            case '"':  buf.push_c('"'); break;
            case '\\': buf.push_c('\\'); break;
            case '/':  buf.push_c('/'); break;
            case 'b':  buf.push_c('\b'); break;
            case 'f':  buf.push_c('\f'); break;
            case 'n':  buf.push_c('\n'); break;
            case 'r':  buf.push_c('\r'); break;
            case 't':  buf.push_c('\t'); break;
            case 'u': {
                guint32 cp;
                if (!parse_hex4(p, &cp)) {
                    set_err(p, "bad \\u escape");
                    return -1;
                }
                /* Surrogate pair handling. */
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (p->pos + 2 <= p->len &&
                        p->src[p->pos] == '\\' && p->src[p->pos+1] == 'u')
                    {
                        p->pos += 2;
                        guint32 low;
                        if (!parse_hex4(p, &low) ||
                            low < 0xDC00 || low > 0xDFFF)
                        {
                            set_err(p, "bad surrogate pair");
                            return -1;
                        }
                        cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                    } else {
                        set_err(p, "lone high surrogate");
                        return -1;
                    }
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    set_err(p, "lone low surrogate");
                    return -1;
                }
                emit_utf8(buf, cp);
                break;
            }
            default:
                set_err(p, "bad escape \\%c", esc);
                return -1;
            }
        } else if (c < 0x20) {
            set_err(p, "control char in string");
            return -1;
        } else {
            gsize s0 = p->pos - 1;
            p->pos += sqgi_json_plain_span(p->src + p->pos, p->len - p->pos);
            buf.append(p->src + s0, (size_t)(p->pos - s0));
        }
    }
    set_err(p, "unterminated string");
    return -1;
}

static int parse_number_into(JsonParser *p, SQObjectPtr &out)
{
    const char *src = p->src;
    gsize len = p->len;
    gsize pos = p->pos;
    gsize start = pos;
    bool negative = false;
    bool is_float = false;
    bool overflow = false;
    uint64_t magnitude = 0;
    int sig_digits = 0;

    if (pos < len && src[pos] == '-') { negative = true; pos++; }
    if (pos < len && src[pos] == '0') {
        pos++;
    } else if (pos < len && (unsigned)(src[pos] - '1') <= 8u) {
        gsize dstart = pos;
        while (pos < len && (unsigned)(src[pos] - '0') <= 9u) {
            unsigned digit = (unsigned)(src[pos] - '0');
            if (SQGI_JSON_LIKELY(pos - dstart < 18)) {
                magnitude = magnitude * 10 + digit;
            } else {
                uint64_t limit = negative ? (uint64_t)INT64_MAX + 1 : (uint64_t)INT64_MAX;
                if (magnitude > (limit - digit) / 10) overflow = true;
                else magnitude = magnitude * 10 + digit;
            }
            pos++;
        }
        sig_digits = (int)(pos - dstart);
    } else {
        p->pos = pos;
        set_err(p, "invalid number"); return -1;
    }

    int frac_digits = 0;
    if (pos < len && src[pos] == '.') {
        is_float = true;
        pos++;
        if (pos >= len || (unsigned)(src[pos] - '0') > 9u) {
            p->pos = pos;
            set_err(p, "digit expected after '.'"); return -1;
        }
        while (pos < len && (unsigned)(src[pos] - '0') <= 9u) {
            unsigned digit = (unsigned)(src[pos] - '0');
            frac_digits++;
            if (sig_digits > 0 || digit != 0) {
                sig_digits++;
                if (sig_digits <= 15) magnitude = magnitude * 10 + digit;
            }
            pos++;
        }
    }
    int exp_val = 0;
    bool exp_overflow = false;
    if (pos < len && (src[pos] == 'e' || src[pos] == 'E')) {
        is_float = true;
        pos++;
        bool exp_neg = false;
        if (pos < len && (src[pos] == '+' || src[pos] == '-')) {
            exp_neg = (src[pos] == '-');
            pos++;
        }
        if (pos >= len || (unsigned)(src[pos] - '0') > 9u) {
            p->pos = pos;
            set_err(p, "digit expected after exponent"); return -1;
        }
        while (pos < len && (unsigned)(src[pos] - '0') <= 9u) {
            if (exp_val < 10000) exp_val = exp_val * 10 + (src[pos] - '0');
            else exp_overflow = true;
            pos++;
        }
        if (exp_neg) exp_val = -exp_val;
    }
    p->pos = pos;

    if (!is_float && !overflow) {
        int64_t result = negative
            ? (magnitude == (UINT64_C(1) << 63) ? INT64_MIN : -(int64_t)magnitude)
            : (int64_t)magnitude;
        out = (SQInteger)result;
        return 0;
    }
    /* Clinger (1990) exact IEEE 754 fast path: <= 15 significant digits and
     * |exp| <= 22 gives a single exact multiply/divide with zero rounding error. */
    if (!exp_overflow && sig_digits <= 15) {
        int total_exp = exp_val - frac_digits;
        if (total_exp >= -22 && total_exp <= 22) {
            double d = (total_exp >= 0)
                ? (double)magnitude * kJsonPow10[total_exp]
                : (double)magnitude / kJsonPow10[-total_exp];
            if (negative) d = -d;
            out = (SQFloat)d;
            return 0;
        }
    }
    double fast;
    if (sqgi_json_parse_double(src + start, src + pos, &fast)) {
        out = (SQFloat)fast;
        return 0;
    }
    gsize n = pos - start;
    char buf[64];
    if (n >= sizeof(buf)) {
        gchar *tmp = g_strndup(src + start, n);
        double d = g_ascii_strtod(tmp, NULL);
        g_free(tmp);
        out = (SQFloat)d;
        return 0;
    }
    memcpy(buf, src + start, n);
    buf[n] = '\0';
    if (!is_float) {
        errno = 0;
        char *end = NULL;
        long long ll = strtoll(buf, &end, 10);
        if (errno != ERANGE && end == buf + n) {
            out = (SQInteger)ll;
            return 0;
        }
    }
    double d = g_ascii_strtod(buf, NULL);
    out = (SQFloat)d;
    return 0;
}

static inline int match_literal(JsonParser *p, const char *lit, gsize n)
{
    if (p->pos + n > p->len) return -1;
    if (memcmp(p->src + p->pos, lit, n) != 0) return -1;
    p->pos += n;
    return 0;
}

static int parse_array_into(JsonParser *p, SQObjectPtr &out)
{
    p->pos++; /* '[' */
    p->depth++;
    if (SQGI_JSON_UNLIKELY(p->depth > SQGI_JSON_MAX_DEPTH)) {
        set_err(p, "nesting too deep"); return -1;
    }
    SQArray *arr = SQArray::Create(p->ss, 0);
    p->v->Push(arr);
    skip_ws(p);
    if (peek(p) == ']') {
        p->pos++;
        p->depth--;
        out = arr;
        p->v->Pop();
        return 0;
    }
    arr->Reserve(4);

    /* Fast register loop for compact numeric arrays (integers & decimals). */
    {
        const char *src = p->src;
        gsize len = p->len;
        gsize pos = p->pos;
        while (pos < len) {
            unsigned char ch = (unsigned char)src[pos];
            if (ch != '-' && (unsigned)(ch - '0') > 9u) break;
            gsize elem_start = pos;
            bool neg = false;
            if (ch == '-') {
                neg = true;
                pos++;
                if (pos >= len) { pos = elem_start; break; }
                ch = (unsigned char)src[pos];
            }
            uint64_t mag = 0;
            int sig_digits = 0;
            if (ch == '0') {
                pos++;
                if (pos < len && (unsigned)(src[pos] - '0') <= 9u) { pos = elem_start; break; }
            } else if ((unsigned)(ch - '1') <= 8u) {
                gsize dstart = pos;
                do {
                    mag = mag * 10 + (unsigned)(src[pos] - '0');
                    pos++;
                } while (pos < len && (unsigned)(src[pos] - '0') <= 9u && (pos - dstart) < 18);
                if (pos < len && (unsigned)(src[pos] - '0') <= 9u) { pos = elem_start; break; }
                sig_digits = (int)(pos - dstart);
            } else {
                pos = elem_start;
                break;
            }

            if (pos < len && (src[pos] == ',' || src[pos] == ']')) {
                SQInteger val = neg ? -(SQInteger)mag : (SQInteger)mag;
                arr->_values.push_back(SQObjectPtr(val));
                if (src[pos] == ',') {
                    pos++;
                    continue;
                }
                p->pos = pos + 1;
                p->depth--;
                out = arr;
                p->v->Pop();
                return 0;
            }

            if (pos < len && src[pos] == '.') {
                pos++;
                if (pos >= len || (unsigned)(src[pos] - '0') > 9u) { pos = elem_start; break; }
                int frac_digits = 0;
                while (pos < len && (unsigned)(src[pos] - '0') <= 9u) {
                    unsigned digit = (unsigned)(src[pos] - '0');
                    frac_digits++;
                    if (sig_digits > 0 || digit != 0) {
                        sig_digits++;
                        if (sig_digits <= 15) mag = mag * 10 + digit;
                    }
                    pos++;
                }
                if (sig_digits <= 15 && frac_digits <= 22 &&
                    pos < len && (src[pos] == ',' || src[pos] == ']'))
                {
                    double d = (double)mag / kJsonPow10[frac_digits];
                    if (neg) d = -d;
                    arr->_values.push_back(SQObjectPtr((SQFloat)d));
                    if (src[pos] == ',') {
                        pos++;
                        continue;
                    }
                    p->pos = pos + 1;
                    p->depth--;
                    out = arr;
                    p->v->Pop();
                    return 0;
                }
            }
            pos = elem_start;
            break;
        }
        p->pos = pos;
    }

    SQObjectPtr item;
    for (;;) {
        skip_ws(p);
        if (parse_value_no_ws(p, item) < 0) return -1;
        arr->_values.push_back(SQObjectPtr());
        _Swap(arr->_values.back(), item);
        skip_ws(p);
        int c = peek(p);
        if (c == ',') { p->pos++; continue; }
        if (c == ']') {
            p->pos++;
            p->depth--;
            out = arr;
            p->v->Pop();
            return 0;
        }
        set_err(p, "expected ',' or ']' in array"); return -1;
    }
}

static int parse_object_into(JsonParser *p, SQObjectPtr &out)
{
    p->pos++; /* '{' */
    p->depth++;
    if (SQGI_JSON_UNLIKELY(p->depth > SQGI_JSON_MAX_DEPTH)) {
        set_err(p, "nesting too deep"); return -1;
    }
    SQTable *tbl = SQTable::Create(p->ss, 8);
    p->v->Push(tbl);
    skip_ws(p);
    if (peek(p) == '}') {
        p->pos++;
        p->depth--;
        out = tbl;
        p->v->Pop();
        return 0;
    }
    SQObjectPtr key, val;
    for (;;) {
        if (SQGI_JSON_UNLIKELY(p->pos >= p->len || p->src[p->pos] != '"')) {
            skip_ws(p);
            if (SQGI_JSON_UNLIKELY(peek(p) != '"')) { set_err(p, "expected string key"); return -1; }
        }
        if (parse_string_into(p, true, key) < 0) return -1;
        if (SQGI_JSON_LIKELY(p->pos < p->len && p->src[p->pos] == ':')) {
            p->pos++;
        } else {
            skip_ws(p);
            if (SQGI_JSON_UNLIKELY(peek(p) != ':')) { set_err(p, "expected ':'"); return -1; }
            p->pos++;
        }
        skip_ws(p);
        if (parse_value_no_ws(p, val) < 0) return -1;
        tbl->NewSlotStrMove(key, val);
        if (SQGI_JSON_LIKELY(p->pos < p->len)) {
            char ch = p->src[p->pos];
            if (ch == ',') { p->pos++; continue; }
            if (ch == '}') {
                p->pos++;
                p->depth--;
                out = tbl;
                p->v->Pop();
                return 0;
            }
        }
        skip_ws(p);
        int c = peek(p);
        if (c == ',') { p->pos++; continue; }
        if (c == '}') {
            p->pos++;
            p->depth--;
            out = tbl;
            p->v->Pop();
            return 0;
        }
        set_err(p, "expected ',' or '}' in object"); return -1;
    }
}

static int parse_value_no_ws(JsonParser *p, SQObjectPtr &out)
{
    int c = peek(p);
    if (SQGI_JSON_UNLIKELY(c < 0)) { set_err(p, "unexpected end of input"); return -1; }
    if (c == '"') return parse_string_into(p, false, out);
    if (c == '-' || (unsigned)(c - '0') <= 9u) return parse_number_into(p, out);
    if (c == '{') return parse_object_into(p, out);
    if (c == '[') return parse_array_into(p, out);
    if (c == 't') {
        if (match_literal(p, "true", 4) < 0) { set_err(p, "bad literal"); return -1; }
        out = true; return 0;
    }
    if (c == 'f') {
        if (match_literal(p, "false", 5) < 0) { set_err(p, "bad literal"); return -1; }
        out = false; return 0;
    }
    if (c == 'n') {
        if (match_literal(p, "null", 4) < 0) { set_err(p, "bad literal"); return -1; }
        out.Null(); return 0;
    }
    set_err(p, "unexpected character '%c'", (char)c);
    return -1;
}

static int parse_value_into(JsonParser *p, SQObjectPtr &out)
{
    skip_ws(p);
    return parse_value_no_ws(p, out);
}

static SQInteger sq_fn_json_parse(HSQUIRRELVM v)
{
    SQInteger top = v->_top - v->_stackbase;
    if (SQGI_JSON_UNLIKELY(top < 2 || sq_type(stack_get(v, 2)) != OT_STRING))
        return sq_throwerror(v, "json.parse: expected a string");
    SQString *input = _string(stack_get(v, 2));

    JsonParser p;
    p.v = v;
    p.ss = _ss(v);
    p.src = input->_val;
    p.len = (gsize)input->_len;

    SQInteger before = top;
    SQObjectPtr result;
    if (parse_value_into(&p, result) < 0) {
        sq_settop(v, before);
        int line, col;
        compute_line_col(p.src, p.pos, &line, &col);
        char msg[320];
        g_snprintf(msg, sizeof(msg), "json.parse: %s at line %d, col %d",
                   p.err[0] ? p.err : "parse error", line, col);
        return sq_throwerror(v, msg);
    }
    skip_ws(&p);
    if (SQGI_JSON_UNLIKELY(p.pos != p.len)) {
        sq_settop(v, before);
        int line, col;
        compute_line_col(p.src, p.pos, &line, &col);
        char msg[160];
        g_snprintf(msg, sizeof(msg),
            "json.parse: trailing garbage at line %d, col %d", line, col);
        return sq_throwerror(v, msg);
    }
    v->Push(result);
    return 1;
}

/* ─── Stringify ───────────────────────────────────────────────────────── */

struct JsonWriter {
    JsonBuf out;
    int     indent;   /* 0 = compact */
    int     depth;
    char    err[160];
    JsonWriter() : indent(0), depth(0) { err[0] = '\0'; }
};

template <bool Pretty>
static int write_value(HSQUIRRELVM v, SQInteger idx, JsonWriter *w);
template <bool Pretty>
static int write_array(HSQUIRRELVM v, SQInteger idx, JsonWriter *w);
template <bool Pretty>
static int write_table(HSQUIRRELVM v, SQInteger idx, JsonWriter *w);

static inline void write_newline_indent(JsonWriter *w)
{
    size_t sp = (size_t)(w->depth * w->indent);
    w->out.reserve_more(1 + sp);
    w->out.data[w->out.len++] = '\n';
    if (sp) {
        memset(w->out.data + w->out.len, ' ', sp);
        w->out.len += sp;
    }
}

static void write_escaped_string_slow(JsonWriter *w, const char *s, gsize n, gsize i)
{
    if (i) {
        memcpy(w->out.data + w->out.len, s, i);
        w->out.len += i;
    }
    while (i < n) {
        unsigned char c = (unsigned char)s[i++];
        switch (c) {
        case '"':  w->out.append("\\\"", 2); break;
        case '\\': w->out.append("\\\\", 2); break;
        case '\b': w->out.append("\\b", 2); break;
        case '\f': w->out.append("\\f", 2); break;
        case '\n': w->out.append("\\n", 2); break;
        case '\r': w->out.append("\\r", 2); break;
        case '\t': w->out.append("\\t", 2); break;
        default:
            if (c < 0x20) {
                static const char hex[] = "0123456789abcdef";
                char buf[6] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 15]};
                w->out.append(buf, 6);
            } else {
                w->out.push_c((char)c);
            }
        }
        if (i < n) {
            gsize span = sqgi_json_plain_span(s + i, n - i);
            if (span) {
                w->out.append(s + i, span);
                i += span;
            }
        }
    }
    w->out.push_c('"');
}

static inline void write_escaped_string(JsonWriter *w, const char *s, gsize n)
{
    w->out.reserve_more(n + 2);
    gsize span = sqgi_json_plain_span(s, n);
    if (SQGI_JSON_LIKELY(span == n)) {
        char *dst = w->out.data + w->out.len;
        dst[0] = '"';
        if (n) memcpy(dst + 1, s, n);
        dst[n + 1] = '"';
        w->out.len += n + 2;
        return;
    }
    w->out.data[w->out.len++] = '"';
    write_escaped_string_slow(w, s, n, span);
}

static inline void write_escaped_key_compact(JsonWriter *w, const char *s, gsize n)
{
    w->out.reserve_more(n + 3);
    gsize span = sqgi_json_plain_span(s, n);
    if (SQGI_JSON_LIKELY(span == n)) {
        char *dst = w->out.data + w->out.len;
        dst[0] = '"';
        if (n) memcpy(dst + 1, s, n);
        dst[n + 1] = '"';
        dst[n + 2] = ':';
        w->out.len += n + 3;
        return;
    }
    w->out.data[w->out.len++] = '"';
    write_escaped_string_slow(w, s, n, span);
    w->out.push_c(':');
}

static void write_int64_slow(JsonBuf &out, SQInteger n)
{
    static const char digits2[201] =
        "0001020304050607080910111213141516171819"
        "2021222324252627282930313233343536373839"
        "4041424344454647484950515253545556575859"
        "6061626364656667686970717273747576777879"
        "8081828384858687888990919293949596979899";
    char buf[24], *end = buf + sizeof(buf), *q = end;
    uint64_t mag = n < 0 ? UINT64_C(0) - (uint64_t)n : (uint64_t)n;
    while (mag >= 100) {
        unsigned r = (unsigned)(mag % 100);
        mag /= 100;
        q -= 2;
        q[0] = digits2[r * 2];
        q[1] = digits2[r * 2 + 1];
    }
    if (mag >= 10) {
        q -= 2;
        q[0] = digits2[mag * 2];
        q[1] = digits2[mag * 2 + 1];
    } else {
        *--q = (char)('0' + mag);
    }
    if (n < 0) *--q = '-';
    size_t len = (size_t)(end - q);
    memcpy(out.data + out.len, q, len);
    out.len += len;
}

static inline void write_int64(JsonBuf &out, SQInteger n)
{
    static const char digits2[201] =
        "0001020304050607080910111213141516171819"
        "2021222324252627282930313233343536373839"
        "4041424344454647484950515253545556575859"
        "6061626364656667686970717273747576777879"
        "8081828384858687888990919293949596979899";
    out.reserve_more(24);
    if ((uint64_t)n < 100u) {
        char *dst = out.data + out.len;
        if ((uint64_t)n < 10u) {
            dst[0] = (char)('0' + n);
            out.len += 1;
        } else {
            dst[0] = digits2[n * 2];
            dst[1] = digits2[n * 2 + 1];
            out.len += 2;
        }
        return;
    }
    write_int64_slow(out, n);
}

/* Scalars never call user code and do not need VM stack traffic. A return
 * value of 1 asks the rooted container/metamethod path to handle the value. */
static inline int write_primitive(const SQObject &value, JsonWriter *w)
{
    SQObjectType t = sq_type(value);
    switch (t) {
    case OT_INTEGER:
        write_int64(w->out, _integer(value));
        return 0;
    case OT_STRING: {
        const SQChar *s = _stringval(value);
        SQInteger slen = _string(value)->_len;
        write_escaped_string(w, s, (gsize)slen);
        return 0;
    }
    case OT_FLOAT: {
        double d = (double)_float(value);
        w->out.reserve_more(G_ASCII_DTOSTR_BUF_SIZE + 4);
        char *dst = w->out.data + w->out.len;
        size_t length = sqgi_json_format_double_json(dst, G_ASCII_DTOSTR_BUF_SIZE + 2, d);
        if (SQGI_JSON_LIKELY(length > 0)) {
            w->out.len += length;
            return 0;
        }
        if (isnan(d) || isinf(d)) {
            g_snprintf(w->err, sizeof(w->err),
                "json.stringify: %s is not representable in JSON",
                isnan(d) ? "NaN" : "Infinity");
            return -1;
        }
        g_ascii_dtostr(dst, G_ASCII_DTOSTR_BUF_SIZE, d);
        length = strlen(dst);
        w->out.len += length;
        bool fractional = false;
        for (size_t k = 0; k < length; k++) {
            char c = dst[k];
            if (c == '.' || c == 'e' || c == 'E' || c == 'n' || c == 'i') {
                fractional = true; break;
            }
        }
        if (!fractional) w->out.append(".0", 2);
        return 0;
    }
    case OT_BOOL: {
        if (_integer(value)) w->out.append("true", 4);
        else w->out.append("false", 5);
        return 0;
    }
    case OT_NULL:
        w->out.append("null", 4);
        return 0;
    default: return 1;
    }
}

template <bool Pretty>
static int write_non_primitive(HSQUIRRELVM v, const SQObjectPtr &raw, JsonWriter *w)
{
    if (SQGI_JSON_UNLIKELY(w->depth > SQGI_JSON_MAX_DEPTH)) {
        g_strlcpy(w->err, "json.stringify: nesting too deep (cycle?)", sizeof(w->err));
        return -1;
    }
    SQObjectType t = sq_type(raw);
    if (t == OT_ARRAY) {
        v->Push(raw);
        int r = write_array<Pretty>(v, -1, w);
        v->Pop();
        return r;
    }
    if (t == OT_TABLE) {
        v->Push(raw);
        int r = write_table<Pretty>(v, -1, w);
        v->Pop();
        return r;
    }
    SQObjectPtr item = _realval(raw);
    int r = write_primitive(item, w);
    if (r != 1) return r;
    v->Push(item);
    r = write_value<Pretty>(v, -1, w);
    v->Pop();
    return r;
}

template <bool Pretty>
static int write_array(HSQUIRRELVM v, SQInteger idx, JsonWriter *w)
{
    SQArray *array = _array(stack_get(v, idx)); // kept alive by the VM stack
    SQInteger len = array->Size();
    if (len == 0) { w->out.append("[]", 2); return 0; }
    if (!Pretty && len > 8) {
        SQObjectType t0 = sq_type(array->_values[0]);
        size_t mult = (t0 == OT_FLOAT) ? 8 : (t0 == OT_INTEGER ? 6 : 4);
        size_t est = (size_t)(len <= 65536 ? len * mult : len * 2);
        w->out.reserve_more(est);
    }
    w->out.push_c('[');
    w->depth++;
    SQInteger i = 0;
    if (!Pretty && len > 4 && sq_type(array->_values[0]) == OT_FLOAT) {
        const SQObjectPtr *vals = &array->_values[0];
        for (; i < len && sq_type(vals[i]) == OT_FLOAT; i++) {
            w->out.reserve_more(32);
            if (i > 0) w->out.data[w->out.len++] = ',';
            double d = (double)_float(vals[i]);
            size_t n = sqgi_json_format_double_json(w->out.data + w->out.len, 30, d);
            if (SQGI_JSON_LIKELY(n > 0)) {
                w->out.len += n;
            } else {
                if (i > 0) w->out.len--; /* undo ',' */
                break;
            }
        }
    }
    for (; i < len; i++) {
        if (i > 0) w->out.push_c(',');
        if (Pretty) write_newline_indent(w);
        const SQObjectPtr &raw = array->_values[i];
        int r = write_primitive(raw, w);
        if (SQGI_JSON_LIKELY(r == 0)) continue;
        if (r < 0) return -1;
        if (write_non_primitive<Pretty>(v, raw, w) < 0) return -1;
        array = _array(stack_get(v, idx));
        if (SQGI_JSON_UNLIKELY(i + 1 < len && i + 1 >= array->Size())) {
            g_snprintf(w->err, sizeof(w->err), "json.stringify: failed to read array element %d", (int)(i + 1));
            return -1;
        }
    }
    w->depth--;
    if (Pretty) write_newline_indent(w);
    w->out.push_c(']');
    return 0;
}

template <bool Pretty>
static int write_table(HSQUIRRELVM v, SQInteger idx, JsonWriter *w)
{
    SQTable *table = _table(stack_get(v, idx));
    SQInteger used = table->CountUsed();
    if (used == 0) { w->out.append("{}", 2); return 0; }
    w->out.push_c('{');
    w->depth++;
    bool first = true;
    SQInteger cap = table->Capacity();
    for (SQInteger i = 0; i < cap; i++) {
        const SQObjectPtr *kptr = NULL, *vptr = NULL;
        if (!table->RawSlotAt(i, &kptr, &vptr)) continue;
        if (SQGI_JSON_UNLIKELY(sq_type(*kptr) != OT_STRING)) {
            g_strlcpy(w->err, "json.stringify: table key must be a string", sizeof(w->err));
            return -1;
        }
        if (!first) w->out.push_c(',');
        first = false;
        if (Pretty) {
            write_newline_indent(w);
            write_escaped_string(w, _stringval(*kptr), (gsize)_string(*kptr)->_len);
            w->out.append(": ", 2);
        } else {
            write_escaped_key_compact(w, _stringval(*kptr), (gsize)_string(*kptr)->_len);
        }
        const SQObjectPtr &raw = *vptr;
        int r = write_primitive(raw, w);
        if (SQGI_JSON_LIKELY(r == 0)) {
            if (--used == 0) break;
            continue;
        }
        if (r < 0) return -1;
        if (write_non_primitive<Pretty>(v, raw, w) < 0) return -1;
        table = _table(stack_get(v, idx));
        cap = table->Capacity();
        if (--used == 0) break;
    }
    w->depth--;
    if (Pretty && !first) write_newline_indent(w);
    w->out.push_c('}');
    return 0;
}

template <bool Pretty>
static int write_value(HSQUIRRELVM v, SQInteger idx, JsonWriter *w)
{
    if (SQGI_JSON_UNLIKELY(w->depth > SQGI_JSON_MAX_DEPTH)) {
        g_strlcpy(w->err, "json.stringify: nesting too deep (cycle?)", sizeof(w->err));
        return -1;
    }
    const SQObjectPtr &val = stack_get(v, idx);
    int primitive = write_primitive(val, w);
    if (primitive != 1) return primitive;
    SQObjectType t = sq_type(val);
    switch(t) {
    case OT_ARRAY:  return write_array<Pretty>(v, idx, w);
    case OT_TABLE:  return write_table<Pretty>(v, idx, w);
    case OT_INSTANCE: {
        /* Try _tojson metamethod. */
        SQInteger aidx = (idx < 0) ? sq_gettop(v) + idx + 1 : idx;
        sq_pushstring(v, "_tojson", -1);
        if (SQ_SUCCEEDED(sq_get(v, aidx)) &&
            (sq_gettype(v, -1) == OT_CLOSURE ||
             sq_gettype(v, -1) == OT_NATIVECLOSURE))
        {
            sq_push(v, aidx); /* this */
            if (SQ_FAILED(sq_call(v, 1, SQTrue, SQTrue))) {
                sq_poptop(v); /* closure */
                g_snprintf(w->err, sizeof(w->err),
                    "json.stringify: _tojson threw");
                return -1;
            }
            w->depth++;
            int r = write_value<Pretty>(v, -1, w);
            w->depth--;
            sq_pop(v, 2); /* result, closure */
            return r;
        }
        sq_poptop(v); /* whatever _tojson resolved to */
        g_snprintf(w->err, sizeof(w->err),
            "json.stringify: instance has no _tojson metamethod");
        return -1;
    }
    default:
        g_snprintf(w->err, sizeof(w->err),
            "json.stringify: unsupported value type");
        return -1;
    }
}

static SQInteger sq_fn_json_stringify(HSQUIRRELVM v)
{
    SQInteger top = v->_top - v->_stackbase;
    if (SQGI_JSON_UNLIKELY(top < 2))
        return sq_throwerror(v, "json.stringify: missing value");
    int indent = 0;
    if (SQGI_JSON_UNLIKELY(top >= 3 && sq_type(stack_get(v, 3)) == OT_INTEGER)) {
        SQInteger n = _integer(stack_get(v, 3));
        if (n < 0) n = 0;
        if (n > 16) n = 16;
        indent = (int)n;
    }

    JsonWriter w;
    w.indent = indent;

    int rc = (indent > 0) ? write_value<true>(v, 2, &w)
                          : write_value<false>(v, 2, &w);
    if (SQGI_JSON_UNLIKELY(rc < 0)) {
        char msg[200];
        g_strlcpy(msg, w.err[0] ? w.err : "json.stringify: error",
                  sizeof(msg));
        return sq_throwerror(v, msg);
    }

    if (w.out.len == 0) {
        v->Push(_ss(v)->GetEmptyString());
    } else {
        SQString *res = SQString::CreateUninterned(_ss(v), (SQInteger)w.out.len, (SQInteger)w.out.len);
        memcpy(res->_val, w.out.data, w.out.len);
        v->Push(res);
    }
    return 1;
}

/* ─── Registration ────────────────────────────────────────────────────── */

void sqgi_json_register_helpers(HSQUIRRELVM v)
{
    sq_pushroottable(v);
    sq_pushstring(v, "sqgi", -1);
    if (SQ_FAILED(sq_rawget(v, -2))) {
        sq_poptop(v);
        return;
    }

    /* sqgi.json = { parse = ..., stringify = ... } */
    sq_pushstring(v, "json", -1);
    sq_newtable(v);

    sq_pushstring(v, "parse", -1);
    sq_newclosure(v, sq_fn_json_parse, 0);
    sq_setnativeclosurename(v, -1, "json.parse");
    sq_newslot(v, -3, SQFalse);

    sq_pushstring(v, "stringify", -1);
    sq_newclosure(v, sq_fn_json_stringify, 0);
    sq_setnativeclosurename(v, -1, "json.stringify");
    sq_newslot(v, -3, SQFalse);

    sq_newslot(v, -3, SQFalse); /* sqgi.json */
    sq_pop(v, 2); /* sqgi, root */
}
