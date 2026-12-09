class OoTransform2D:
    def __init__(self, x, y, vx, vy):
        self.x = x
        self.y = y
        self.vx = vx
        self.vy = vy

    def apply_impulse(self, ax, ay, dt):
        self.vx = self.vx + ax * dt
        self.vy = self.vy + ay * dt

    def integrate(self, dt):
        self.x = self.x + self.vx * dt
        self.y = self.y + self.vy * dt
        self.vx = self.vx * 0.875 - self.x * 0.0625
        self.vy = self.vy * 0.875 - self.y * 0.0625

    def energy(self):
        return 0.5 * (self.vx * self.vx + self.vy * self.vy) + 0.25 * (self.x * self.x + self.y * self.y)


class OoSimEntity:
    def __init__(self, x, y, vx, vy, mass):
        self.body = OoTransform2D(x, y, vx, vy)
        self.mass = mass
        self.hp = 100.0

    def step(self, dt, fx, fy):
        inv = 1.0 / self.mass
        self.body.apply_impulse(fx * inv, fy * inv, dt)
        self.body.integrate(dt)
        return self.body.energy() * self.mass


class OoDroneEntity(OoSimEntity):
    def __init__(self, x, y, vx, vy, mass, thrust):
        super().__init__(x, y, vx, vy, mass)
        self.thrust = thrust

    def step(self, dt, fx, fy):
        e = super().step(dt, fx + self.thrust, fy - self.thrust * 0.5)
        self.hp = self.hp * 0.9375 + 6.25
        return e + self.hp * 0.0625


class OoTurretEntity(OoSimEntity):
    def __init__(self, x, y, vx, vy, mass, shield):
        super().__init__(x, y, vx, vy, mass)
        self.shield = shield

    def step(self, dt, fx, fy):
        e = super().step(dt, fx * 0.25, fy * 0.25)
        self.shield = self.shield * 0.75 + 12.5
        return e + self.shield * 0.03125


def oo_entity_simulation_kernel(n):
    entities = [
        OoDroneEntity(1.0, -0.5, 0.25, 0.125, 2.0, 0.5),
        OoTurretEntity(-1.5, 0.5, -0.125, 0.25, 4.0, 20.0),
        OoDroneEntity(0.5, 1.25, -0.25, -0.125, 1.0, 0.25),
        OoTurretEntity(0.25, -1.0, 0.125, -0.25, 2.0, 16.0),
        OoDroneEntity(-0.75, 0.75, 0.5, -0.25, 4.0, 0.75),
        OoTurretEntity(1.25, 0.25, -0.25, 0.5, 8.0, 24.0),
    ]
    total = 0.0
    for i in range(n):
        fx = float((i & 7) - 3) * 0.125
        fy = float(((i >> 1) & 7) - 4) * 0.125
        for k in range(6):
            total = total + entities[k].step(0.125, fx, fy) * 0.001
    return total
