function make_lcg_closure(seed) {
  let state = seed & 0x3fffffff;
  return function() {
    state = (state * 48271 + 12345) & 0x3fffffff;
    return state;
  };
}

function make_accum_closure(init, step) {
  let acc = init;
  return function(x) {
    acc = (acc + x * step) & 0x3fffffff;
    return acc;
  };
}

function closure_stateful_prng_kernel(n) {
  const r1 = make_lcg_closure(1337);
  const r2 = make_lcg_closure(424242);
  const acc = make_accum_closure(7, 3);
  let total = 0;
  for (let i = 0; i < n; i++) {
    const a = r1();
    const b = r2();
    total = acc(((a ^ b) >> 8) & 1023);
  }
  return total;
}
