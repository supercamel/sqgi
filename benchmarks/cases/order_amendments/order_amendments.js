function order_amendments_kernel(n) {
  const orders = new Map();
  let settled = 0;
  for (let i = 0; i < n; ++i) {
    const id = (i * 47) % 251 - 125;
    const units = (i * 13) % 31 + 1;
    if (!orders.has(id)) {
      orders.set(id, units);
    } else if (i % 5 === 0) {
      settled += orders.get(id);
      orders.delete(id);
    } else {
      orders.set(id, orders.get(id) + units);
    }
  }
  for (let id = -125; id <= 125; ++id) {
    if (orders.has(id)) settled += (id + 126) * orders.get(id);
  }
  return settled;
}
