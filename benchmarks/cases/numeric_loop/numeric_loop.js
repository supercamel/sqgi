function numeric_loop_kernel(n) {
  let acc = 13;
  for (let i = 0; i < n; i++) acc = (acc + (i % 997) * 31 + (acc % 17) * 7 + 11) % 1000000007;
  return acc;
}
