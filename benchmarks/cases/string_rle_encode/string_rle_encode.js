function string_rle_encode_kernel(n) {
  const inputs = [
    'aaabbbbbccdddddeeeffggggg',
    'zzzzzyyyyxxxwwvvuuuuutttt',
    'aabbaabbaabbaabbaabb',
    'mmmmmmmnnnnnnnnooooooo'
  ];
  let total = 0;
  for (let i = 0; i < n; i++) {
    const s = inputs[i & 3];
    const len = s.length;
    let out = '';
    let k = 0;
    while (k < len) {
      const ch = s.charCodeAt(k);
      let run = 1;
      while (k + run < len && s.charCodeAt(k + run) === ch) run++;
      out += s.slice(k, k + 1) + run.toString();
      k += run;
    }
    total += out.length * 7 + out.charCodeAt(0) + out.charCodeAt(out.length - 1);
  }
  return total;
}
