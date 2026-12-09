function dp_clamp_scale(v, lo = 0, hi = 255, mult = 3) {
  if (v < lo) v = lo;
  if (v > hi) v = hi;
  return v * mult;
}

function dp_var_mix(seed, ...args) {
  let acc = seed;
  for (let i = 0; i < args.length; i++) {
    acc = (acc * 5 + args[i] + i) & 0x3fffffff;
  }
  return acc;
}

function default_params_varargs_kernel(n) {
  let total = 0;
  for (let i = 0; i < n; i++) {
    const x = (i * 19) & 511;
    const a = dp_clamp_scale(x);
    const b = dp_clamp_scale(x, 20);
    const c = dp_clamp_scale(x, 10, 120, 2);
    const d = dp_var_mix(i & 31, a & 63, b & 63);
    const e = dp_var_mix(d & 63, a & 31, b & 31, c & 31, i & 15);
    total = (total + a + b + c + d + e) & 0x3fffffff;
  }
  return total;
}
