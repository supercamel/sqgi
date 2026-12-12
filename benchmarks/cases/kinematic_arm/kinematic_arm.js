class ArmPose {
  constructor(x, y, c, s) { this.x = x; this.y = y; this.c = c; this.s = s; }
  extend(angle, length) {
    const u = Math.cos(angle), v = Math.sin(angle);
    const c = this.c * u - this.s * v, s = this.s * u + this.c * v;
    return new ArmPose(this.x + length * c, this.y + length * s, c, s);
  }
  error2(x, y) {
    const dx = this.x - x, dy = this.y - y;
    return dx * dx + dy * dy;
  }
}

class ArmJoint {
  constructor(length, rate) { this.length = length; this.rate = rate; this.angle = 0; }
  turn(parent, goal) {
    this.angle += (goal - this.angle) * this.rate;
    return parent.extend(this.angle, this.length);
  }
}

class PlanarArm {
  constructor() {
    this.origin = new ArmPose(0, 0, 1, 0);
    this.shoulder = new ArmJoint(2, 0.125);
    this.elbow = new ArmJoint(1.5, 0.25);
    this.wrist = null;
    this.tool = new ArmJoint(0.25, 0.5);
  }
  stepPose(x, y) {
    const a = this.shoulder.turn(this.origin, x);
    const b = this.elbow.turn(a, y - this.shoulder.angle);
    const c = this.wrist.turn(b, x * y);
    const tip = this.tool.turn(c, -this.wrist.angle);
    return tip.error2(3 + x, y) + b.error2(2, y) * 0.25;
  }
}

function kinematic_arm_kernel(n) {
  const arm = new PlanarArm(), normal = new ArmJoint(1, 0.25), spare = new ArmJoint(0.75, 0.5);
  let total = 0;
  for (let i = 0; i < n; ++i) {
    if ((i & 127) === 0) arm.wrist = (i & 128) ? spare : normal;
    total += arm.stepPose(((i * 7 & 255) - 128) / 128, ((i * 11 & 127) - 64) / 64);
  }
  return total;
}
