function packet_queue_kernel(n) {
  const empty = {value: 0};
  const queue = new Array(16).fill(empty);
  let total = 0;
  for (let i = 0; i < n; ++i) {
    const slot = i & 15;
    const old = queue[slot];
    const packet = {value: (i * 37 + total) & 1023};
    if ((packet.value & 3) === 1) packet.extra = i & 31;
    queue[slot] = packet;
    const delta = "extra" in old ? old.extra : 0;
    total = (total + old.value + delta) & 0x3fffffff;
  }
  return total + queue[0].value;
}
