// Shared length-aware search and string.split semantics. Neither input
// needs a trailing zero. The global split function has different rules.
#ifndef SQSTRINGSPLIT_H
#define SQSTRINGSPLIT_H

inline const SQChar *sq_find_substr(const SQChar *hay, SQInteger hlen, const SQChar *needle, SQInteger nlen)
{
    if(nlen == 0) return hay;
    if(nlen > hlen) return NULL;
    const SQInteger limit = hlen - nlen;
#ifndef SQUNICODE
    // Only candidate starts with room for the entire needle are eligible.
    // Both operands can contain NUL, including the first separator byte.
    const SQChar *end = hay + limit + 1;
    while(hay < end) {
        auto *hit = static_cast<const SQChar *>(memchr(hay, needle[0], end - hay));
        if(!hit || nlen == 1) return hit;
        if(hit[1] == needle[1] && (nlen == 2 || memcmp(hit + 2, needle + 2, nlen - 2) == 0))
            return hit;
        hay = hit + 1;
    }
#else
    for(SQInteger i = 0; i <= limit; ++i) {
        if(hay[i] == needle[0] && memcmp(hay + i, needle, (size_t)nlen * sizeof(SQChar)) == 0)
            return hay + i;
    }
#endif
    return NULL;
}

template<class Append>
inline void sq_split_fields(const SQChar *str, SQInteger length, const SQChar *sep,
                            SQInteger sep_len, SQInteger limit, Append append)
{
    if(limit == 1) {
        append(0, length);
    } else if(!sep_len) {
        const SQInteger count = limit > 0 && limit < length ? limit : length;
        for(SQInteger i = 0; i < count; ++i)
            append(i, i + 1 == count ? length - i : 1);
    } else {
        // Nonpositive limits mean unlimited. The final field retains the
        // entire suffix, even when the last delimiter ends the string.
        SQInteger pos = 0;
        while(limit != 1) {
            const auto *hit = sq_find_substr(str + pos, length - pos, sep, sep_len);
            if(!hit) break;
            const SQInteger idx = hit - str;
            append(pos, idx - pos);
            pos = idx + sep_len;
            if(limit > 0) --limit;
        }
        append(pos, length - pos);
    }
}
#endif
