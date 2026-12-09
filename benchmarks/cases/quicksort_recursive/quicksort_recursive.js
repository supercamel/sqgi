function qsort_rec(arr, lo, hi) {
  if (lo >= hi) return;
  const pivot = arr[(lo + hi) >> 1];
  let i = lo;
  let j = hi;
  while (i <= j) {
    while (arr[i] < pivot) i++;
    while (arr[j] > pivot) j--;
    if (i <= j) {
      const t = arr[i];
      arr[i] = arr[j];
      arr[j] = t;
      i++;
      j--;
    }
  }
  if (lo < j) qsort_rec(arr, lo, j);
  if (i < hi) qsort_rec(arr, i, hi);
}

function quicksort_recursive_kernel(n) {
  const arr = new Array(16);
  let total = 0;
  for (let i = 0; i < n; i++) {
    let s = (i * 37 + 19) & 1023;
    for (let k = 0; k < 16; k++) {
      s = (s * 73 + 41) & 1023;
      arr[k] = s;
    }
    qsort_rec(arr, 0, 15);
    total = (total + arr[0] + arr[7] * 3 + arr[15] * 7) & 0x3fffffff;
  }
  return total;
}
