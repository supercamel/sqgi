function undo_history_kernel(n) {
  let head = null, sum = 0;
  for (let i = 0; i < n; i++) {
    if ((i & 127) === 0) head = null;
    if (head !== null && (i & 7) >= 6) {
      head = head.prev;
    } else {
      const old = head === null ? 0 : head.value;
      head = {value: (old * 13 + i) & 65535, prev: head};
    }
    if (head !== null) sum = (sum + head.value) & 0x3fffffff;
  }
  return sum;
}
