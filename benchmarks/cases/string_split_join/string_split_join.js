function string_split_join_kernel(n) {
  const rows = [
    'alpha,beta,gamma,delta,epsilon,zeta',
    'one,two,three,four,five,six,seven',
    'red,green,blue,cyan,magenta,yellow',
    'north,south,east,west,up,down'
  ];
  let total = 0;
  for (let i = 0; i < n; i++) {
    const parts = rows[i & 3].split(',');
    const joined = parts.join('|');
    total += parts.length * 17 + joined.length + joined.charCodeAt(0) + joined.charCodeAt(joined.length - 1);
  }
  return total;
}
