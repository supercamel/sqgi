function regex_nfa_match_one(pat, text) {
    // Parse pattern into atoms (char or '.'=256) and quantifiers (0=exact, 1='*', 2='+', 3='?')
    local atom = array(32, 0)
    local quant = array(32, 0)
    local plen = pat.len()
    local m = 0
    local pi = 0
    while (pi < plen) {
        local ch = pat[pi]
        atom[m] = ch == 46 ? 256 : ch
        pi++
        if (pi < plen && (pat[pi] == 42 || pat[pi] == 43 || pat[pi] == 63)) {
            local q = pat[pi]
            quant[m] = q == 42 ? 1 : (q == 43 ? 2 : 3)
            pi++
        } else {
            quant[m] = 0
        }
        m++
    }
    // Bitmask of active NFA states (state k means before atom k; state m is accept)
    local cur = 1
    // Epsilon closure for '*' and '?'
    for (local k = 0; k < m; k++) {
        if ((cur & (1 << k)) != 0 && (quant[k] == 1 || quant[k] == 3)) {
            cur = cur | (1 << (k + 1))
        }
    }
    local tlen = text.len()
    for (local ti = 0; ti < tlen; ti++) {
        local c = text[ti]
        local nxt = 0
        for (local k = 0; k < m; k++) {
            if ((cur & (1 << k)) != 0) {
                local a = atom[k]
                if (a == 256 || a == c) {
                    local q = quant[k]
                    if (q == 1 || q == 2) {
                        nxt = nxt | (1 << k) | (1 << (k + 1))
                    } else {
                        nxt = nxt | (1 << (k + 1))
                    }
                }
            }
        }
        // Epsilon closure
        for (local k = 0; k < m; k++) {
            if ((nxt & (1 << k)) != 0 && (quant[k] == 1 || quant[k] == 3)) {
                nxt = nxt | (1 << (k + 1))
            }
        }
        cur = nxt
        if (cur == 0) return 0
    }
    return (cur & (1 << m)) != 0 ? 1 : 0
}

function regex_nfa_match_kernel(n) {
    local pats = [
        "a+b*c?d",
        "sqgi.*llvm.+jit",
        "x.?y+z*",
        "h.llo.*world!"
    ]
    local texts = [
        "aaabbbd",
        "sqgi_fast_llvm_18_jit",
        "xayyyzz",
        "hello_sqgi_world!"
    ]
    local total = 0
    for (local i = 0; i < n; i++) {
        local t = texts[i & 3]
        for (local k = 0; k < 4; k++) {
            total += regex_nfa_match_one(pats[k], t) * (k + 1)
        }
    }
    return total
}
