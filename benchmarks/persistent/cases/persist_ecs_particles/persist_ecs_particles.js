class PersistParticle {
  constructor(x, y, vx, vy, life) {
    this.x = x; this.y = y; this.vx = vx; this.vy = vy; this.life = life;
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

class PersistWorld {
  constructor() {
    this.pool = [];
    for (let k = 0; k < 32; k++) {
      this.pool.push(new PersistParticle(
        ((k & 3) - 1) * 0.5,
        1.0 + (k & 7) * 0.25,
        ((k & 7) - 3) * 0.125,
        0.5 - (k & 3) * 0.125,
        8 + (k & 7)
      ));
    }
  }
  tick_batch(i) {
    let sum = 0.0;
    for (let k = 0; k < 4; k++) {
      const idx = (i * 4 + k) & 31;
      sum = sum + this.pool[idx].tick(0.0625, i + k) * 0.001;
    }
    return sum;
  }
}

function persist_ecs_particles_setup() { return new PersistWorld(); }
function persist_ecs_particles_step(world, i) { return world.tick_batch(i); }
globalThis.persist_ecs_particles_setup = persist_ecs_particles_setup;
globalThis.persist_ecs_particles_step = persist_ecs_particles_step;
