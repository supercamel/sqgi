class SpringVec {
  constructor(x, y) { this.x = x; this.y = y; }
  plus(v) { return new SpringVec(this.x + v.x, this.y + v.y); }
  minus(v) { return new SpringVec(this.x - v.x, this.y - v.y); }
  scale(k) { return new SpringVec(this.x * k, this.y * k); }
  norm2() { return this.x * this.x + this.y * this.y; }
}

class SpringNode {
  constructor() { this.pos = new SpringVec(0, 0); this.vel = new SpringVec(0, 0); }
  advance(force) {
    this.vel = this.vel.scale(0.875).plus(force).minus(this.pos.scale(0.03125));
    this.pos = this.pos.plus(this.vel);
    return this.vel.norm2() + this.pos.norm2() * 0.03125;
  }
  coupleNodes(other, x, y) {
    const pull = other.pos.minus(this.pos).scale(0.0625);
    const first = this.advance(pull.plus(new SpringVec(x, y)));
    return first * 0.25 + other.advance(pull.scale(-1));
  }
}

function spring_ring_kernel(n) {
  const nodes = Array.from({length: 4}, () => new SpringNode());
  let held = nodes[0].pos, total = 0;
  for (let i = 0; i < n; ++i) {
    const a = nodes[i & 3], b = (i & 31) === 31 ? a : nodes[(i + 1) & 3];
    if ((i & 15) === 0) held = a.pos;
    const x = ((i * 13 & 63) - 31) / 512, y = ((i * 29 & 127) - 63) / 1024;
    total += a.coupleNodes(b, x, y) + held.norm2();
  }
  return total;
}
