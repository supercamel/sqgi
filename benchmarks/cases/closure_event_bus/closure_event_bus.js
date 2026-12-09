function closure_event_bus_kernel(n) {
  let c0 = 1;
  let c1 = 5;
  let c2 = 13;
  let c3 = 29;
  const handlers = [
    function(v) { c0 = (c0 + v * 3) & 0x3fffffff; return c0; },
    function(v) { c1 = (c1 ^ (v * 7 + 1)) & 0x3fffffff; return c1; },
    function(v) { c2 = (c2 + ((v + 11) >> 1)) & 0x3fffffff; return c2; },
    function(v) { c3 = (c3 + v * v + 1) & 0x3fffffff; return c3; },
  ];
  let total = 0;
  for (let i = 0; i < n; i++) {
    const h1 = handlers[i & 3];
    const h2 = handlers[(i * 3 + 1) & 3];
    total = (total + h1(i & 63) + h2((i >> 2) & 31)) & 0x3fffffff;
  }
  return total;
}
