def regex_nfa_match_one(pat, text):
    atom = [0] * 32
    quant = [0] * 32
    plen = len(pat)
    m = 0
    pi = 0
    while pi < plen:
        ch = ord(pat[pi])
        atom[m] = 256 if ch == 46 else ch
        pi += 1
        if pi < plen and ord(pat[pi]) in (42, 43, 63):
            q = ord(pat[pi])
            quant[m] = 1 if q == 42 else (2 if q == 43 else 3)
            pi += 1
        else:
            quant[m] = 0
        m += 1
    cur = 1
    for k in range(m):
        if (cur & (1 << k)) != 0 and (quant[k] == 1 or quant[k] == 3):
            cur |= (1 << (k + 1))
    for ch in text:
        c = ord(ch)
        nxt = 0
        for k in range(m):
            if (cur & (1 << k)) != 0:
                a = atom[k]
                if a == 256 or a == c:
                    q = quant[k]
                    if q == 1 or q == 2:
                        nxt |= (1 << k) | (1 << (k + 1))
                    else:
                        nxt |= (1 << (k + 1))
        for k in range(m):
            if (nxt & (1 << k)) != 0 and (quant[k] == 1 or quant[k] == 3):
                nxt |= (1 << (k + 1))
        cur = nxt
        if cur == 0:
            return 0
    return 1 if (cur & (1 << m)) != 0 else 0

def regex_nfa_match_kernel(n):
    pats = ["a+b*c?d", "sqgi.*llvm.+jit", "x.?y+z*", "h.llo.*world!"]
    texts = ["aaabbbd", "sqgi_fast_llvm_18_jit", "xayyyzz", "hello_sqgi_world!"]
    total = 0
    for i in range(n):
        t = texts[i & 3]
        for k in range(4):
            total += regex_nfa_match_one(pats[k], t) * (k + 1)
    return total
