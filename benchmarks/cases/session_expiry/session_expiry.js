function session_expiry_kernel(n) {
  const pending = Object.create(null), closed = Object.create(null);
  let total = 0;
  for (let i = 0; i < n; ++i) {
    const id = "client/" + ((i * 41 + (i >> 3)) & 255).toString();
    if (id in pending) {
      if ((i & 3) === 0) {
        const hits = pending[id];
        delete pending[id];
        closed[id] = hits;
        total = (total + 17 * hits) & 0x3fffffff;
      } else {
        pending[id] += 1;
      }
    } else {
      pending[id] = 1;
      if (id in closed) total = (total + closed[id]) & 0x3fffffff;
    }
  }
  return total + 257 * Object.keys(pending).length + Object.keys(closed).length;
}
