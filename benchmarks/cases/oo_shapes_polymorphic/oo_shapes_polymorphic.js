class OoShape {
  area() { return 0.0; }
  perimeter() { return 0.0; }
  scale(f) {}
}

class OoCircle extends OoShape {
  constructor(r) { super(); this.r = r; }
  area() { return 3.141592653589793 * this.r * this.r; }
  perimeter() { return 6.283185307179586 * this.r; }
  scale(f) { this.r = this.r * f; }
}

class OoRect extends OoShape {
  constructor(w, h) { super(); this.w = w; this.h = h; }
  area() { return this.w * this.h; }
  perimeter() { return 2.0 * (this.w + this.h); }
  scale(f) { this.w = this.w * f; this.h = this.h * f; }
}

class OoTriangle extends OoShape {
  constructor(b, h, side) { super(); this.b = b; this.h = h; this.side = side; }
  area() { return 0.5 * this.b * this.h; }
  perimeter() { return this.b + 2.0 * this.side; }
  scale(f) { this.b = this.b * f; this.h = this.h * f; this.side = this.side * f; }
}

class OoCapsule extends OoShape {
  constructor(r, len) { super(); this.r = r; this.len = len; }
  area() { return 3.141592653589793 * this.r * this.r + 2.0 * this.r * this.len; }
  perimeter() { return 6.283185307179586 * this.r + 2.0 * this.len; }
  scale(f) { this.r = this.r * f; this.len = this.len * f; }
}

function oo_shapes_polymorphic_kernel(n) {
  const shapes = [
    new OoCircle(1.5),
    new OoRect(2.0, 3.5),
    new OoTriangle(4.0, 2.5, 3.0),
    new OoCapsule(1.0, 4.0),
    new OoCircle(2.25),
    new OoRect(1.5, 2.0),
    new OoTriangle(3.0, 2.0, 2.5),
    new OoCapsule(0.75, 3.0),
  ];
  let total = 0.0;
  for (let i = 0; i < n; i++) {
    const base = (i & 1) * 4;
    for (let k = 0; k < 4; k++) {
      const s = shapes[base + k];
      total = total + s.area() * 0.001 + s.perimeter() * 0.0005;
    }
    const target = shapes[i & 7];
    target.scale((i & 8) === 0 ? 2.0 : 0.5);
  }
  return total;
}
