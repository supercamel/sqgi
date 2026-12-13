function rolling_tally_kernel(n) {
  let value = 13;
  const credit = x => { value += x; };
  const charge = x => {
    value = (value - x) & 65535;
    return value;
  };
  let total = 0;
  for (let i = 0; i < n; ++i) {
    credit((i * 7) & 31);
    if (i & 4) credit(3);
    total += charge((i * 11) & 31);
  }
  return total + value;
}
