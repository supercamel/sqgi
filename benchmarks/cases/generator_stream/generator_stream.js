function* gen_filtered_seq(seed, count) {
  let x = seed & 1023;
  for (let k = 0; k < count; k++) {
    x = (x * 13 + 7) & 1023;
    if ((x & 1) === 0) {
      yield (x >> 1) + k;
    } else {
      yield x * 3 + 1;
    }
  }
}

function generator_stream_kernel(n) {
  let total = 0;
  for (let i = 0; i < n; i++) {
    let acc = 0;
    for (const v of gen_filtered_seq(i * 5 + 3, 8)) {
      acc = (acc + v) & 0x3fffffff;
    }
    total = (total + acc) & 0x3fffffff;
  }
  return total;
}
