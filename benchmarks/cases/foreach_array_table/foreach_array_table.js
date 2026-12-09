function foreach_array_table_kernel(n) {
  const arr = [3, 11, 7, 19, 2, 13, 5, 17, 23, 29, 31, 37, 41, 43, 47, 53];
  const tbl = {
    alpha: 10, beta: 20, gamma: 30, delta: 40,
    eps: 50, zeta: 60, eta: 70, theta: 80,
  };
  const keys = ["alpha", "beta", "gamma", "delta", "eps", "zeta", "eta", "theta"];
  let total = 0;
  for (let i = 0; i < n; i++) {
    let asum = 0;
    for (let idx = 0; idx < arr.length; idx++) {
      asum = asum + arr[idx] * (idx + 1);
    }
    arr[i & 15] = (arr[i & 15] + 3) & 255;
    total = (total + asum) & 0x3fffffff;
    if ((i & 3) === 0) {
      let tsum = 0;
      for (const [k, v] of Object.entries(tbl)) {
        tsum = tsum + k.length * 17 + v;
      }
      const mk = keys[(i >> 2) & 7];
      tbl[mk] = (tbl[mk] + 5) & 511;
      total = (total + tsum) & 0x3fffffff;
    }
  }
  return total;
}
