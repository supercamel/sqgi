function make_integrator(seed, weight) {
  let state = seed;
  return sample => {
    state = (state * weight + sample) & 65535;
    return state;
  };
}

function dual_integrator_kernel(n) {
  const left = make_integrator(13, 3);
  const right = make_integrator(91, 5);
  let total = 0;
  for (let i = 0; i < n; ++i) {
    const update = (i & 4) === 0 ? left : right;
    total += update(i & 255);
  }
  return total + left(0) - right(0);
}
