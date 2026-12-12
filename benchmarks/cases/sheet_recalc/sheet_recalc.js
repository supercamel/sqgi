function sheet_recalc_kernel(n) {
  const values = new Array(128).fill(0), queued = new Array(128).fill(false);
  let sum = 0;
  for (let i = 0; i < n; i++) {
    const col = (i * 13) & 31;
    values[col] = (i * 17 + 1) & 255;
    const work = [col];
    for (let p = 0; p < work.length; p++) {
      const k = work[p];
      if (k >= 32) {
        const left = k - 32;
        const right = (k & 31) === 31 ? left - 31 : left + 1;
        values[k] = (values[left] * 3 + values[right]) & 65535;
        queued[k] = false;
      }
      if (k >= 96) continue;
      const other = (k & 31) === 0 ? k + 63 : k + 31;
      if (!queued[k+32]) {
        work.push(k+32);
        queued[k+32] = true;
      }
      if (!queued[other]) {
        work.push(other);
        queued[other] = true;
      }
    }
    sum = (sum + values[96 + col] + values[96 + ((col + 29) & 31)]) & 0x3fffffff;
  }
  return sum;
}
