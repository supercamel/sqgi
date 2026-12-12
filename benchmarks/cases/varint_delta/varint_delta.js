function varint_delta_kernel(n) {
  const bytes = [2, 5, 128, 1, 145, 9, 0, 191, 203, 3, 64, 128, 128, 128, 1, 17];
  let pos = 0, value = 0, sum = 0;
  for (let i = 0; i < n; i++) {
    let bits = 0, shift = 0;
    while (true) {
      const b = bytes[pos++];
      bits |= (b & 127) << shift;
      if (b < 128) break;
      shift += 7;
    }
    if (pos === bytes.length) pos = 0;
    const delta = (bits >> 1) ^ -(bits & 1);
    value = (value + delta) & 0xffffff;
    sum = (sum + value) & 0x3fffffff;
  }
  return sum;
}
