def glob_match(pat, s):
    pi = 0
    si = 0
    plen = len(pat)
    slen = len(s)
    star_p = -1
    star_s = 0
    while si < slen:
        if pi < plen and (pat[pi] == '?' or pat[pi] == s[si]):
            pi += 1
            si += 1
        elif pi < plen and pat[pi] == '*':
            star_p = pi
            star_s = si
            pi += 1
        elif star_p >= 0:
            pi = star_p + 1
            star_s += 1
            si = star_s
        else:
            return 0
    while pi < plen and pat[pi] == '*':
        pi += 1
    return 1 if pi == plen else 0


def string_glob_match_kernel(n):
    paths = [
        'src/jit/backend_llvm.cpp',
        'test/cpp/test_sqjit_llvm.cpp',
        'benchmarks/cases/mandelbrot.nut',
        'docs/guide/intro.md',
    ]
    pats = [
        'src/*/backend_*.cpp',
        'test/*/test_*_llvm.cpp',
        'benchmarks/*/*.nut',
        '*.cpp',
    ]
    total = 0
    for i in range(n):
        p = paths[i & 3]
        for k in range(4):
            total += glob_match(pats[k], p) * (k + 1)
    return total
