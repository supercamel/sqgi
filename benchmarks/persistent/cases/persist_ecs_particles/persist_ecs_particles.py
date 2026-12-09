class PersistParticle:
    __slots__ = ("x", "y", "vx", "vy", "life")
    def __init__(self, x, y, vx, vy, life):
        self.x = x; self.y = y; self.vx = vx; self.vy = vy; self.life = life
    def tick(self, dt, seed):
        self.vy = self.vy - 0.5 * dt
        self.x = self.x + self.vx * dt
        self.y = self.y + self.vy * dt
        if self.y < 0.0:
            self.y = -self.y
            self.vy = -self.vy * 0.75
        self.vx = self.vx * 0.984375
        self.life = self.life - 1
        if self.life <= 0:
            self.x = float((seed & 7) - 3) * 0.25
            self.y = 1.5
            self.vx = float(((seed >> 3) & 7) - 3) * 0.25
            self.vy = 0.75
            self.life = 12 + (seed & 7)
        return self.x * self.x + self.y * self.y + self.vx * self.vx + self.vy * self.vy

class PersistWorld:
    __slots__ = ("pool",)
    def __init__(self):
        self.pool = [
            PersistParticle(
                float((k & 3) - 1) * 0.5,
                1.0 + float(k & 7) * 0.25,
                float((k & 7) - 3) * 0.125,
                0.5 - float(k & 3) * 0.125,
                8 + (k & 7),
            ) for k in range(32)
        ]
    def tick_batch(self, i):
        s = 0.0
        for k in range(4):
            idx = (i * 4 + k) & 31
            s = s + self.pool[idx].tick(0.0625, i + k) * 0.001
        return s

def persist_ecs_particles_setup(): return PersistWorld()
def persist_ecs_particles_step(world, i): return world.tick_batch(i)
