function stack_fold_kernel(n) {
  const stack = [], view = stack;
  let total = 0;
  for (let i = 0; i < n; ++i) {
    const value = ((i * 59) ^ (i >> 3)) & 1023;
    stack.push(value);
    if ((value & 63) === 7 || view.length >= 96) {
      while (view.length > 0)
        total = (total * 31 + stack.pop()) & 0x3fffffff;
    }
  }
  while (view.length > 0)
    total = (total * 31 + stack.pop()) & 0x3fffffff;
  return total;
}
