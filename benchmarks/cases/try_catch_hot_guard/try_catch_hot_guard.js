function tc_safe_step(x, d) {
  if (d === 0) throw 1;
  return Math.trunc((x * 7 + 13) / d);
}

function try_catch_hot_guard_kernel(n) {
  let total = 0;
  try {
    for (let i = 0; i < n; i++) {
      let acc = (i * 11 + 5) & 255;
      for (let k = 0; k < 4; k++) {
        acc = (acc + ((i + k) * 3) + (acc >> 2)) & 0x3fffffff;
      }
      const d = (i & 63) === 63 ? 0 : ((i & 7) + 1);
      try {
        total = (total + tc_safe_step(acc & 1023, d)) & 0x3fffffff;
      } catch (e) {
        total = (total + 99) & 0x3fffffff;
      }
    }
  } catch (outer_err) {
    return -1;
  }
  return total;
}
