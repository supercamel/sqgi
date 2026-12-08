function string_concat_build_kernel(n) {
  const frags = ['ab', 'cde', 'f12', 'ghij', 'k9', 'lmno', 'pq34', 'rst'];
  let total = 0;
  for (let i = 0; i < n; i++) {
    let s = '';
    for (let k = 0; k < 16; k++) {
      s += frags[(i + k) & 7];
    }
    const len = s.length;
    total += len + s.charCodeAt(0) + s.charCodeAt(len - 1);
  }
  return total;
}
