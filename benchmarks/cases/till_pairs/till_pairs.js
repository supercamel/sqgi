class Till {
  constructor(k) { this.cash = k * 11 + 50; }
  post(amount) { this.cash += amount; }
}
function settle_tills(tills, n) {
  let total = 0;
  for (let i = 0; i < n; ++i) {
    const a = tills[(i * 5) & 15], b = tills[(i >> 3) & 15];
    const amount = (i & 7) + 1;
    a.post(-amount);
    b.post(amount);
    total = (total + a.cash * 3 + b.cash) & 0x3fffffff;
  }
  return total;
}
function till_pairs_kernel(n) {
  const tills = [];
  for (let k = 0; k < 16; ++k) tills.push(new Till(k));
  tills[9] = tills[3];
  let total = settle_tills(tills, n);
  for (let k = 0; k < 16; ++k) total += (k + 1) * tills[k].cash;
  return total;
}
