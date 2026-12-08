function scalar_branch_step(acc, i) {
  let delta = 0;
  if (i % 2 === 0) delta = i % 17;
  else delta = 0 - (i % 13);
  return (acc + delta + 97) % 1000003;
}
function branch_call_kernel(n) {
  let acc = 7;
  for (let i = 0; i < n; i++) acc = scalar_branch_step(acc, i);
  return acc;
}
