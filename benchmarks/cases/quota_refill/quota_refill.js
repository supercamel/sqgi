function refillRows(rows, n, width, start) {
  let used = 0;
  for (let i = 0; i < n; ++i) {
    const r = rows[(i * 11 + start) % width];
    r.credit = (r.credit + r.rate + (i & 15)) & 4095;
    r.ticks++;
    used = (used + (r.credit >> 3) * r.ticks) & 0x3fffffff;
  }
  return used;
}

function quota_refill_kernel(n) {
  const rows = [];
  for (let k = 0; k < 29; ++k) {
    if (k % 3 === 0) rows.push({rate: k + 7, credit: k, ticks: 0});
    else rows.push({ticks: 0, credit: k, rate: k + 7});
  }
  let score = refillRows(rows, n, rows.length, 9);
  for (const r of rows) score += r.credit + r.ticks;
  return score;
}
