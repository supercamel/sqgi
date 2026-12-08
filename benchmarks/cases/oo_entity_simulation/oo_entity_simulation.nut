class OoTransform2D {
    x = 0.0
    y = 0.0
    vx = 0.0
    vy = 0.0
    constructor(x, y, vx, vy) {
        this.x = x
        this.y = y
        this.vx = vx
        this.vy = vy
    }
    function apply_impulse(ax, ay, dt) {
        this.vx = this.vx + ax * dt
        this.vy = this.vy + ay * dt
    }
    function integrate(dt) {
        this.x = this.x + this.vx * dt
        this.y = this.y + this.vy * dt
        this.vx = this.vx * 0.875 - this.x * 0.0625
        this.vy = this.vy * 0.875 - this.y * 0.0625
    }
    function energy() {
        return 0.5 * (this.vx * this.vx + this.vy * this.vy) + 0.25 * (this.x * this.x + this.y * this.y)
    }
}

class OoSimEntity {
    body = null
    mass = 1.0
    hp = 100.0
    constructor(x, y, vx, vy, mass) {
        this.body = OoTransform2D(x, y, vx, vy)
        this.mass = mass
        this.hp = 100.0
    }
    function step(dt, fx, fy) {
        local inv = 1.0 / this.mass
        this.body.apply_impulse(fx * inv, fy * inv, dt)
        this.body.integrate(dt)
        return this.body.energy() * this.mass
    }
}

class OoDroneEntity extends OoSimEntity {
    thrust = 0.0
    constructor(x, y, vx, vy, mass, thrust) {
        base.constructor(x, y, vx, vy, mass)
        this.thrust = thrust
    }
    function step(dt, fx, fy) {
        local e = base.step(dt, fx + this.thrust, fy - this.thrust * 0.5)
        this.hp = this.hp * 0.9375 + 6.25
        return e + this.hp * 0.0625
    }
}

class OoTurretEntity extends OoSimEntity {
    shield = 0.0
    constructor(x, y, vx, vy, mass, shield) {
        base.constructor(x, y, vx, vy, mass)
        this.shield = shield
    }
    function step(dt, fx, fy) {
        local e = base.step(dt, fx * 0.25, fy * 0.25)
        this.shield = this.shield * 0.75 + 12.5
        return e + this.shield * 0.03125
    }
}

function oo_entity_simulation_kernel(n) {
    local entities = [
        OoDroneEntity(1.0, -0.5, 0.25, 0.125, 2.0, 0.5),
        OoTurretEntity(-1.5, 0.5, -0.125, 0.25, 4.0, 20.0),
        OoDroneEntity(0.5, 1.25, -0.25, -0.125, 1.0, 0.25),
        OoTurretEntity(0.25, -1.0, 0.125, -0.25, 2.0, 16.0),
        OoDroneEntity(-0.75, 0.75, 0.5, -0.25, 4.0, 0.75),
        OoTurretEntity(1.25, 0.25, -0.25, 0.5, 8.0, 24.0)
    ]
    local total = 0.0
    for (local i = 0; i < n; i++) {
        local fx = ((i & 7) - 3).tofloat() * 0.125
        local fy = (((i >> 1) & 7) - 4).tofloat() * 0.125
        for (local k = 0; k < 6; k++) {
            total = total + entities[k].step(0.125, fx, fy) * 0.001
        }
    }
    return total
}
