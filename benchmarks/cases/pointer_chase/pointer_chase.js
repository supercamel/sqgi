function pointer_chase_kernel(n) {
  const links = new Array(32768).fill(0);
  let seed = 17;
  for (let j = 1; j < links.length; j++) {
    seed = (seed * 25173 + 13849) & 65535;
    const k = seed % j;
    links[j] = links[k];
    links[k] = j;
  }
  let pos = 0, sum = 0;
  for (let i = 0; i < n; i++) {
    for (let hop = 0; hop < 8; hop++) pos = links[pos];
    sum = (sum + pos) & 0x3fffffff;
  }
  return sum;
}
