inline Int regex_nfa_match_one(const char *pat, Int plen, const char *text, Int tlen) {
    Int atom[32] = {}, quant[32] = {};
    Int m = 0, pi = 0;
    while (pi < plen) {
        Int ch = static_cast<unsigned char>(pat[pi]);
        atom[m] = ch == 46 ? 256 : ch;
        pi++;
        if (pi < plen && (pat[pi] == '*' || pat[pi] == '+' || pat[pi] == '?')) {
            char q = pat[pi];
            quant[m] = q == '*' ? 1 : (q == '+' ? 2 : 3);
            pi++;
        } else {
            quant[m] = 0;
        }
        m++;
    }
    Int cur = 1;
    for (Int k = 0; k < m; k++) {
        if ((cur & (1LL << k)) != 0 && (quant[k] == 1 || quant[k] == 3)) cur |= (1LL << (k + 1));
    }
    for (Int ti = 0; ti < tlen; ti++) {
        Int c = static_cast<unsigned char>(text[ti]);
        Int nxt = 0;
        for (Int k = 0; k < m; k++) {
            if ((cur & (1LL << k)) != 0) {
                Int a = atom[k];
                if (a == 256 || a == c) {
                    Int q = quant[k];
                    if (q == 1 || q == 2) nxt |= (1LL << k) | (1LL << (k + 1));
                    else nxt |= (1LL << (k + 1));
                }
            }
        }
        for (Int k = 0; k < m; k++) {
            if ((nxt & (1LL << k)) != 0 && (quant[k] == 1 || quant[k] == 3)) nxt |= (1LL << (k + 1));
        }
        cur = nxt;
        if (cur == 0) return 0;
    }
    return (cur & (1LL << m)) != 0 ? 1 : 0;
}

inline Int regex_nfa_match(Int n) {
    static const std::string pats[4] = {"a+b*c?d", "sqgi.*llvm.+jit", "x.?y+z*", "h.llo.*world!"};
    static const std::string texts[4] = {"aaabbbd", "sqgi_fast_llvm_18_jit", "xayyyzz", "hello_sqgi_world!"};
    Int total = 0;
    for (Int i = 0; i < n; i++) {
        const std::string &t = texts[i & 3];
        for (Int k = 0; k < 4; k++) {
            total += regex_nfa_match_one(pats[k].data(), static_cast<Int>(pats[k].size()),
                                         t.data(), static_cast<Int>(t.size())) * (k + 1);
        }
    }
    return total;
}
