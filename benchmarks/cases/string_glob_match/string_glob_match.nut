function glob_match(pat, str) {
    local pi = 0, si = 0
    local plen = pat.len(), slen = str.len()
    local star_p = -1, star_s = 0
    while (si < slen) {
        if (pi < plen && (pat[pi] == 63 || pat[pi] == str[si])) {
            pi++
            si++
        } else if (pi < plen && pat[pi] == 42) {
            star_p = pi
            star_s = si
            pi++
        } else if (star_p >= 0) {
            pi = star_p + 1
            star_s++
            si = star_s
        } else {
            return 0
        }
    }
    while (pi < plen && pat[pi] == 42) pi++
    return pi == plen ? 1 : 0
}

function string_glob_match_kernel(n) {
    local paths = [
        "src/jit/backend_llvm.cpp",
        "test/cpp/test_sqjit_llvm.cpp",
        "benchmarks/cases/mandelbrot.nut",
        "docs/guide/intro.md"
    ]
    local pats = [
        "src/*/backend_*.cpp",
        "test/*/test_*_llvm.cpp",
        "benchmarks/*/*.nut",
        "*.cpp"
    ]
    local total = 0
    for (local i = 0; i < n; i++) {
        local p = paths[i & 3]
        for (local k = 0; k < 4; k++) {
            total += glob_match(pats[k], p) * (k + 1)
        }
    }
    return total
}
