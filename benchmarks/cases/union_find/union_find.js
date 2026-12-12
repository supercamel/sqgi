function union_find_kernel(n) {
  const parent = new Array(256).fill(0), size = new Array(256).fill(0);
  let seed = 19, sum = 0;
  for (let i = 0; i < n; i++) {
    if ((i & 511) === 0) {
      for (let j = 0; j < 256; j++) {
        parent[j] = j;
        size[j] = 1;
      }
    }
    seed = (seed * 25173 + 13849) & 65535;
    let a = seed >> 8, b = seed & 255;
    while (parent[a] !== a) {
      parent[a] = parent[parent[a]];
      a = parent[a];
    }
    while (parent[b] !== b) {
      parent[b] = parent[parent[b]];
      b = parent[b];
    }
    if (size[a] < size[b]) {
      const tmp = a;
      a = b;
      b = tmp;
    }
    if (a !== b) {
      parent[b] = a;
      size[a] += size[b];
    }
    sum = (sum + a * 3 + size[a]) & 0x3fffffff;
  }
  return sum;
}
