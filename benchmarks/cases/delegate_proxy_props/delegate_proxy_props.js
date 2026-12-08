function make_virtual_props(a, b, c) {
  const data = [a, b, c];
  return new Proxy({}, {
    get(_, k) {
      if (k === "x") return data[0];
      if (k === "y") return data[1];
      if (k === "z") return data[2];
      if (k === "sum") return data[0] + data[1] + data[2];
      return undefined;
    },
    set(_, k, v) {
      if (k === "x") { data[0] = v; return true; }
      if (k === "y") { data[1] = v; return true; }
      if (k === "z") { data[2] = v; return true; }
      return false;
    },
  });
}

function delegate_proxy_props_kernel(n) {
  const base_cfg = { mult: 3, bias: 7 };
  const cfg = Object.create(base_cfg);
  cfg.shift = 2;
  const p = make_virtual_props(1, 2, 3);
  let total = 0;
  for (let i = 0; i < n; i++) {
    const m = cfg.mult;
    const b = cfg.bias;
    const sh = cfg.shift;
    p.x = (p.x + m + (i & 7)) & 255;
    p.y = (p.y + b + ((i >> 2) & 7)) & 255;
    p.z = (p.z + (p.x >> sh)) & 255;
    total = (total + p.sum) & 0x3fffffff;
  }
  return total;
}
