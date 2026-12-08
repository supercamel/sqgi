function glob_match(pat, str) {
  let pi = 0, si = 0;
  const plen = pat.length, slen = str.length;
  let star_p = -1, star_s = 0;
  while (si < slen) {
    if (pi < plen && (pat.charCodeAt(pi) === 63 || pat.charCodeAt(pi) === str.charCodeAt(si))) {
      pi++; si++;
    } else if (pi < plen && pat.charCodeAt(pi) === 42) {
      star_p = pi; star_s = si; pi++;
    } else if (star_p >= 0) {
      pi = star_p + 1; star_s++; si = star_s;
    } else {
      return 0;
    }
  }
  while (pi < plen && pat.charCodeAt(pi) === 42) pi++;
  return pi === plen ? 1 : 0;
}

function string_glob_match_kernel(n) {
  const paths = [
    'src/jit/backend_llvm.cpp',
    'test/cpp/test_sqjit_llvm.cpp',
    'benchmarks/cases/mandelbrot.nut',
    'docs/guide/intro.md'
  ];
  const pats = [
    'src/*/backend_*.cpp',
    'test/*/test_*_llvm.cpp',
    'benchmarks/*/*.nut',
    '*.cpp'
  ];
  let total = 0;
  for (let i = 0; i < n; i++) {
    const p = paths[i & 3];
    for (let k = 0; k < 4; k++) {
      total += glob_match(pats[k], p) * (k + 1);
    }
  }
  return total;
}
