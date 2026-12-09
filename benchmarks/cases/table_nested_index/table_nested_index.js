function table_nested_index_kernel(n) {
  const keys = ["red", "green", "blue", "gold", "cyan", "lime", "pink", "gray"];
  const index = {};
  for (let ki = 0; ki < keys.length; ki++) {
    const bucket = [];
    for (let j = 0; j < 6; j++) {
      bucket.push((ki * 13 + j * 7 + 1) & 127);
    }
    index[keys[ki]] = bucket;
  }
  let total = 0;
  for (let i = 0; i < n; i++) {
    const k = keys[(i * 3 + 1) & 7];
    const b = index[k];
    let s = 0;
    for (const v of b) s = s + v;
    b[i % 6] = (b[i % 6] + (i & 15)) & 255;
    total = (total + s) & 0x3fffffff;
  }
  return total;
}
