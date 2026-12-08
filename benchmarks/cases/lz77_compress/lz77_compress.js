function lz77_compress_kernel(n) {
  const samples = [
    "abracadabra_abracadabra_cadabra!",
    "the_quick_brown_fox_the_quick_fox",
    "aaaaabbbbbcccccdddddaaaaabbbbbcc",
    "sqgi_llvm_jit_sqgi_llvm_fast_jit",
  ];
  let total = 0;
  for (let i = 0; i < n; i++) {
    const s = samples[i & 3];
    const len = s.length;
    let pos = 0, tokens = 0, acc = 0;
    while (pos < len) {
      let best_len = 0, best_dist = 0;
      const wstart = pos > 16 ? pos - 16 : 0;
      for (let j = wstart; j < pos; j++) {
        let mlen = 0;
        while (pos + mlen < len && mlen < 12 && s.charCodeAt(j + mlen) === s.charCodeAt(pos + mlen)) {
          mlen++;
        }
        if (mlen > best_len) { best_len = mlen; best_dist = pos - j; }
      }
      if (best_len >= 3) {
        acc += best_dist * 17 + best_len * 31;
        pos += best_len;
      } else {
        acc += s.charCodeAt(pos);
        pos++;
      }
      tokens++;
    }
    total += acc + tokens * 7;
  }
  return total;
}
