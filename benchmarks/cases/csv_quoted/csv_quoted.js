function csv_quoted_kernel(n) {
  const rows = ['17,"red, blue",9', '5,,alpha,2', '"x""y",6,"end"', '8,"",,32,'];
  let sum = 0;
  for (let i = 0; i < n; i++) {
    const s = rows[i & 3];
    let quoted = false, field = 1;
    for (let j = 0; j < s.length; j++) {
      const c = s.charCodeAt(j);
      if (c === 34) {
        if (quoted && j + 1 < s.length && s.charCodeAt(j+1) === 34) {
          j++;
        } else {
          quoted = !quoted;
          continue;
        }
      } else if (c === 44 && !quoted) {
        field++;
        continue;
      }
      sum += field * c;
    }
    sum = (sum + field) & 0x3fffffff;
  }
  return sum;
}
