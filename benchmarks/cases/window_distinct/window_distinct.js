function window_distinct_kernel(n) {
  const window = new Array(1024).fill(0), counts = new Array(2048).fill(0);
  let seed = 71, distinct = 0, sum = 0;
  for (let i = 0; i < n; i++) {
    const slot = i & 1023;
    if (i >= 1024) {
      const old = window[slot];
      counts[old]--;
      if (counts[old] === 0) distinct--;
    }
    seed = (seed * 25173 + 13849) & 65535;
    const key = seed >> 5;
    window[slot] = key;
    if (counts[key] === 0) distinct++;
    counts[key]++;
    sum = (sum + distinct) & 0x3fffffff;
  }
  return sum;
}
