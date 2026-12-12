class CurvePoint {
  constructor(x, y) { this.x = x; this.y = y; }
  toward(b, t) {
    return new CurvePoint(this.x + (b.x - this.x) * t, this.y + (b.y - this.y) * t);
  }
  distance(b) {
    const dx = b.x - this.x, dy = b.y - this.y;
    return Math.sqrt(dx * dx + dy * dy);
  }
}

class CubicCurve {
  constructor() {
    this.start = new CurvePoint(0, 0);
    this.finish = new CurvePoint(8, 1);
  }
  point(a, b, t) {
    const u = this.start.toward(a, t);
    const v = a.toward(b, t);
    const w = b.toward(this.finish, t);
    return u.toward(v, t).toward(v.toward(w, t), t);
  }
  measureArc(x, y) {
    const a = new CurvePoint(x, 4);
    const b = new CurvePoint(6, y);
    let prev = this.start;
    let length = 0;
    for (let k = 1; k <= 16; ++k) {
      const next = this.point(a, b, k / 16);
      length += prev.distance(next);
      prev = next;
    }
    return length;
  }
}

function curve_length_kernel(n) {
  const curve = new CubicCurve();
  let total = 0;
  for (let i = 0; i < n; ++i) {
    total += curve.measureArc((i & 127) / 32, (i * 23 & 255) / 32 - 4);
  }
  return total;
}
