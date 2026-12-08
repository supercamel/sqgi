#pragma once

static Int glob_match(const std::string &pat, const std::string &str) {
    std::size_t pi = 0, si = 0;
    const std::size_t plen = pat.size(), slen = str.size();
    Int star_p = -1;
    std::size_t star_s = 0;
    while (si < slen) {
        if (pi < plen && (pat[pi] == '?' || pat[pi] == str[si])) {
            ++pi; ++si;
        } else if (pi < plen && pat[pi] == '*') {
            star_p = static_cast<Int>(pi);
            star_s = si;
            ++pi;
        } else if (star_p >= 0) {
            pi = static_cast<std::size_t>(star_p + 1);
            ++star_s;
            si = star_s;
        } else {
            return 0;
        }
    }
    while (pi < plen && pat[pi] == '*') ++pi;
    return pi == plen ? 1 : 0;
}

BENCH_NOINLINE Int string_glob_match(Int n) {
    static const std::string paths[4] = {
        "src/jit/backend_llvm.cpp",
        "test/cpp/test_sqjit_llvm.cpp",
        "benchmarks/cases/mandelbrot.nut",
        "docs/guide/intro.md"
    };
    static const std::string pats[4] = {
        "src/*/backend_*.cpp",
        "test/*/test_*_llvm.cpp",
        "benchmarks/*/*.nut",
        "*.cpp"
    };
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        const std::string &p = paths[i & 3];
        for (int k = 0; k < 4; ++k) {
            total += glob_match(pats[k], p) * (k + 1);
        }
    }
    return total;
}
