function string_slice_search_kernel(n) {
  const records = [
    'id=42;name=sqgi;score=987;flag=1;mode=fast;',
    'id=105;name=llvm;score=1234;flag=0;mode=opt;',
    'id=7;name=jit;score=555;flag=1;mode=native;',
    'id=888;name=bench;score=42;flag=0;mode=test;'
  ];
  let total = 0;
  for (let i = 0; i < n; i++) {
    const rec = records[i & 3];
    let pos = 0;
    const rlen = rec.length;
    while (pos < rlen) {
      const eq = rec.indexOf('=', pos);
      if (eq < 0) break;
      const semi = rec.indexOf(';', eq + 1);
      if (semi < 0) break;
      const key = rec.slice(pos, eq);
      const val = rec.slice(eq + 1, semi);
      total += key.length * 3 + val.length * 5 + key.charCodeAt(0) + val.charCodeAt(0);
      pos = semi + 1;
    }
  }
  return total;
}
