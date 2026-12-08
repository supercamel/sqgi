function knapsack_01_dp_kernel(n) {
  const CAP = 48;
  const dp = new Array(49).fill(0);
  let total = 0;
  for (let i = 0; i < n; i++) {
    for (let c = 0; c <= CAP; c++) dp[c] = 0;
    for (let item = 0; item < 16; item++) {
      const wt = ((item * 5 + i) & 15) + 2;
      const val = ((item * 11 + 7) & 31) + 5;
      for (let c = CAP; c >= wt; c--) {
        const cand = dp[c - wt] + val;
        if (cand > dp[c]) dp[c] = cand;
      }
    }
    total += dp[CAP];
  }
  return total;
}
