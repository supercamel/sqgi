class TrackPoint {
  constructor() { this.x = 0.0; this.y = 0.0; }
  travel(x, y) {
    let dx = x - this.x, dy = y - this.y;
    if (dx < 0.0) dx = -dx;
    if (dy < 0.0) dy = -dy;
    this.x = x;
    this.y = y;
    return dx + dy;
  }
}

function taxicab_tracks_kernel(n) {
  const points = [];
  for (let k = 0; k < 16; ++k) points.push(new TrackPoint());
  let total = 0.0;
  for (let i = 0; i < n; ++i) {
    const k = (i + (i >> 3)) & 15;
    const x = (((i * 73) & 255) - 128) * 0.125;
    const y = (((i * 43) & 511) - 256) * 0.0625;
    total += points[k].travel(x, y);
  }
  for (let k = 0; k < 16; ++k) total += (k + 1) * (points[k].x - points[k].y);
  return total;
}
