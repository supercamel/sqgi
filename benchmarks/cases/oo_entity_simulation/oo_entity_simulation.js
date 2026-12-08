class OoTransform2D {
  constructor(x, y, vx, vy) {
    this.x = x;
    this.y = y;
    this.vx = vx;
    this.vy = vy;
  }
  apply_impulse(ax, ay, dt) {
    this.vx = this.vx + ax * dt;
    this.vy = this.vy + ay * dt;
  }
  integrate(dt) {
    this.x = this.x + this.vx * dt;
    this.y = this.y + this.vy * dt;
    this.vx = this.vx * 0.875 - this.x * 0.0625;
    this.vy = this.vy * 0.875 - this.y * 0.0625;
  }
  energy() {
    return 0.5 * (this.vx * this.vx + this.vy * this.vy) + 0.25 * (this.x * this.x + this.y * this.y);
  }
}

class OoSimEntity {
  constructor(x, y, vx, vy, mass) {
    this.body = new OoTransform2D(x, y, vx, vy);
    this.mass = mass;
    this.hp = 100.0;
  }
  step(dt, fx, fy) {
    const inv = 1.0 / this.mass;
    this.body.apply_impulse(fx * inv, fy * inv, dt);
    this.body.integrate(dt);
    return this.body.energy() * this.mass;
  }
}

class OoDroneEntity extends OoSimEntity {
  constructor(x, y, vx, vy, mass, thrust) {
    super(x, y, vx, vy, mass);
    this.thrust = thrust;
  }
  step(dt, fx, fy) {
    const e = super.step(dt, fx + this.thrust, fy - this.thrust * 0.5);
    this.hp = this.hp * 0.9375 + 6.25;
    return e + this.hp * 0.0625;
  }
}

class OoTurretEntity extends OoSimEntity {
  constructor(x, y, vx, vy, mass, shield) {
    super(x, y, vx, vy, mass);
    this.shield = shield;
  }
  step(dt, fx, fy) {
    const e = super.step(dt, fx * 0.25, fy * 0.25);
    this.shield = this.shield * 0.75 + 12.5;
    return e + this.shield * 0.03125;
  }
}

function oo_entity_simulation_kernel(n) {
  const entities = [
    new OoDroneEntity(1.0, -0.5, 0.25, 0.125, 2.0, 0.5),
    new OoTurretEntity(-1.5, 0.5, -0.125, 0.25, 4.0, 20.0),
    new OoDroneEntity(0.5, 1.25, -0.25, -0.125, 1.0, 0.25),
    new OoTurretEntity(0.25, -1.0, 0.125, -0.25, 2.0, 16.0),
    new OoDroneEntity(-0.75, 0.75, 0.5, -0.25, 4.0, 0.75),
    new OoTurretEntity(1.25, 0.25, -0.25, 0.5, 8.0, 24.0),
  ];
  let total = 0.0;
  for (let i = 0; i < n; i++) {
    const fx = ((i & 7) - 3) * 0.125;
    const fy = (((i >> 1) & 7) - 4) * 0.125;
    for (let k = 0; k < 6; k++) {
      total = total + entities[k].step(0.125, fx, fy) * 0.001;
    }
  }
  return total;
}
