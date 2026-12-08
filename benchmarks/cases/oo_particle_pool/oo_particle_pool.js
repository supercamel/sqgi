class OoParticle {
  constructor(x, y, vx, vy, life) {
    this.x = x;
    this.y = y;
    this.vx = vx;
    this.vy = vy;
    this.life = life;
  }
  tick(dt, seed) {
    this.vy = this.vy - 0.5 * dt;
    this.x = this.x + this.vx * dt;
    this.y = this.y + this.vy * dt;
    if (this.y < 0.0) {
      this.y = -this.y;
      this.vy = -this.vy * 0.75;
    }
    this.vx = this.vx * 0.984375;
    this.life = this.life - 1;
    if (this.life <= 0) {
      this.x = ((seed & 7) - 3) * 0.25;
      this.y = 1.5;
      this.vx = (((seed >> 3) & 7) - 3) * 0.25;
      this.vy = 0.75;
      this.life = 12 + (seed & 7);
    }
    return this.x * this.x + this.y * this.y + this.vx * this.vx + this.vy * this.vy;
  }
}

function oo_particle_pool_kernel(n) {
  const pool = [];
  for (let k = 0; k < 16; k++) {
    pool.push(new OoParticle(
      ((k & 3) - 1) * 0.5,
      1.0 + (k & 7) * 0.25,
      ((k & 7) - 3) * 0.125,
      0.5 - (k & 3) * 0.125,
      8 + (k & 7)
    ));
  }
  let total = 0.0;
  for (let i = 0; i < n; i++) {
    for (let k = 0; k < 4; k++) {
      const idx = (i * 4 + k) & 15;
      total = total + pool[idx].tick(0.0625, i + k) * 0.001;
    }
  }
  return total;
}
