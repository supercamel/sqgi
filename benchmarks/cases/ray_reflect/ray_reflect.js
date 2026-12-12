class RayDirection {
  constructor(x, y) { this.x = x; this.y = y; }
  sub(b) { return new RayDirection(this.x - b.x, this.y - b.y); }
  mul(k) { return new RayDirection(this.x * k, this.y * k); }
  dot(b) { return this.x * b.x + this.y * b.y; }
  bounce(normal, restitution = 1) {
    return this.sub(normal.mul((1 + restitution) * this.dot(normal)));
  }
  reflectRay(x, y) {
    const first = this.bounce(new RayDirection(x, y));
    const second = first.bounce(new RayDirection(-y, x), 0.75);
    return second.dot(this) + first.dot(second) * 0.25;
  }
}

function ray_reflect_kernel(n) {
  let total = 0;
  for (let i = 0; i < n; ++i) {
    const ray = new RayDirection(((i * 13 & 255) - 128) * 0.015625, (i & 63) * 0.03125);
    const a = (i * 31 & 127) * 0.0078125;
    const scale = 1 / Math.sqrt(a * a + 1);
    total += ray.reflectRay(a * scale, scale);
  }
  return total;
}
