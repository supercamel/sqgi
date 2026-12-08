function regex_nfa_match_one(pat, text) {
  const atom = new Array(32).fill(0);
  const quant = new Array(32).fill(0);
  const plen = pat.length;
  let m = 0, pi = 0;
  while (pi < plen) {
    const ch = pat.charCodeAt(pi);
    atom[m] = ch === 46 ? 256 : ch;
    pi++;
    if (pi < plen && (pat.charCodeAt(pi) === 42 || pat.charCodeAt(pi) === 43 || pat.charCodeAt(pi) === 63)) {
      const q = pat.charCodeAt(pi);
      quant[m] = q === 42 ? 1 : (q === 43 ? 2 : 3);
      pi++;
    } else {
      quant[m] = 0;
    }
    m++;
  }
  let cur = 1;
  for (let k = 0; k < m; k++) {
    if ((cur & (1 << k)) !== 0 && (quant[k] === 1 || quant[k] === 3)) cur |= (1 << (k + 1));
  }
  const tlen = text.length;
  for (let ti = 0; ti < tlen; ti++) {
    const c = text.charCodeAt(ti);
    let nxt = 0;
    for (let k = 0; k < m; k++) {
      if ((cur & (1 << k)) !== 0) {
        const a = atom[k];
        if (a === 256 || a === c) {
          const q = quant[k];
          if (q === 1 || q === 2) nxt |= (1 << k) | (1 << (k + 1));
          else nxt |= (1 << (k + 1));
        }
      }
    }
    for (let k = 0; k < m; k++) {
      if ((nxt & (1 << k)) !== 0 && (quant[k] === 1 || quant[k] === 3)) nxt |= (1 << (k + 1));
    }
    cur = nxt;
    if (cur === 0) return 0;
  }
  return (cur & (1 << m)) !== 0 ? 1 : 0;
}

function regex_nfa_match_kernel(n) {
  const pats = ["a+b*c?d", "sqgi.*llvm.+jit", "x.?y+z*", "h.llo.*world!"];
  const texts = ["aaabbbd", "sqgi_fast_llvm_18_jit", "xayyyzz", "hello_sqgi_world!"];
  let total = 0;
  for (let i = 0; i < n; i++) {
    const t = texts[i & 3];
    for (let k = 0; k < 4; k++) total += regex_nfa_match_one(pats[k], t) * (k + 1);
  }
  return total;
}
