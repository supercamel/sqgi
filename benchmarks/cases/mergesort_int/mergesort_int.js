function mergesort_int_kernel(n) {
  const N = 64;
  const a = new Array(64).fill(0);
  const tmp = new Array(64).fill(0);
  let total = 0;
  for (let i = 0; i < n; i++) {
    let x = (Math.imul(i, 1103515245) + 12345) & 0x7fffffff;
    for (let k = 0; k < N; k++) {
      x = (Math.imul(x, 1103515245) + 12345) & 0x7fffffff;
      a[k] = x & 4095;
    }
    for (let width = 1; width < N; width *= 2) {
      for (let left = 0; left < N; left += width * 2) {
        const mid = Math.min(left + width, N);
        const right = Math.min(left + width * 2, N);
        let l = left, r = mid, o = left;
        while (l < mid && r < right) {
          if (a[l] <= a[r]) tmp[o++] = a[l++];
          else tmp[o++] = a[r++];
        }
        while (l < mid) tmp[o++] = a[l++];
        while (r < right) tmp[o++] = a[r++];
        for (let k = left; k < right; k++) a[k] = tmp[k];
      }
    }
    total += a[0] + a[31] * 3 + a[63] * 5;
  }
  return total;
}
