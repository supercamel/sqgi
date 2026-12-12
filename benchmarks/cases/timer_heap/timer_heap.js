function timer_heap_kernel(n) {
  const heap = [];
  for (let j = 0; j < 128; j++) heap.push(j);
  let sum = 0;
  for (let i = 0; i < n; i++) {
    const first = heap[0], id = first & 127;
    const due = first + (1 + ((id * 11 + i) & 63)) * 128;
    let p = 0;
    while (2 * p + 1 < 128) {
      let child = 2 * p + 1;
      if (child + 1 < 128 && heap[child+1] < heap[child]) child++;
      if (due <= heap[child]) break;
      heap[p] = heap[child];
      p = child;
    }
    heap[p] = due;
    sum = (sum + first) & 0x3fffffff;
  }
  return sum;
}
