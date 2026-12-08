def lz77_compress_kernel(n):
    samples = [
        "abracadabra_abracadabra_cadabra!",
        "the_quick_brown_fox_the_quick_fox",
        "aaaaabbbbbcccccdddddaaaaabbbbbcc",
        "sqgi_llvm_jit_sqgi_llvm_fast_jit",
    ]
    total = 0
    for i in range(n):
        s = samples[i & 3]
        nlen = len(s)
        pos = 0
        tokens = 0
        acc = 0
        while pos < nlen:
            best_len = 0
            best_dist = 0
            wstart = pos - 16 if pos > 16 else 0
            for j in range(wstart, pos):
                mlen = 0
                while pos + mlen < nlen and mlen < 12 and s[j + mlen] == s[pos + mlen]:
                    mlen += 1
                if mlen > best_len:
                    best_len = mlen
                    best_dist = pos - j
            if best_len >= 3:
                acc += best_dist * 17 + best_len * 31
                pos += best_len
            else:
                acc += ord(s[pos])
                pos += 1
            tokens += 1
        total += acc + tokens * 7
    return total
