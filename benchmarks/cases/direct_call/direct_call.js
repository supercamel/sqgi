function scalar_step(acc, a, b) {
  return (acc * 33 + a * 17 - b * 9 + 97) % 1000003;
}
function direct_call_kernel(n) {
  let acc = 7;
  for (let i = 0; i < n; i++) acc = scalar_step(acc, i % 251, i % 127);
  return acc;
}
