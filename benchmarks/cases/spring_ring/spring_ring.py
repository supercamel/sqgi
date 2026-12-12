class Vec:
    def __init__(self, x, y):
        self.x, self.y = x, y

    def plus(self, v):
        return Vec(self.x + v.x, self.y + v.y)

    def minus(self, v):
        return Vec(self.x - v.x, self.y - v.y)

    def scale(self, k):
        return Vec(self.x * k, self.y * k)

    def norm2(self):
        return self.x * self.x + self.y * self.y


class Node:
    def __init__(self):
        self.pos, self.vel = Vec(0.0, 0.0), Vec(0.0, 0.0)

    def advance(self, force):
        self.vel = self.vel.scale(0.875).plus(force).minus(self.pos.scale(0.03125))
        self.pos = self.pos.plus(self.vel)
        return self.vel.norm2() + self.pos.norm2() * 0.03125

    def couple_nodes(self, other, x, y):
        pull = other.pos.minus(self.pos).scale(0.0625)
        first = self.advance(pull.plus(Vec(x, y)))
        return first * 0.25 + other.advance(pull.scale(-1.0))


def spring_ring_kernel(n):
    nodes = [Node() for _ in range(4)]
    held, total = nodes[0].pos, 0.0
    for i in range(n):
        a = nodes[i & 3]
        b = a if (i & 31) == 31 else nodes[(i + 1) & 3]
        if (i & 15) == 0:
            held = a.pos
        x, y = ((i * 13 & 63) - 31) / 512, ((i * 29 & 127) - 63) / 1024
        total += a.couple_nodes(b, x, y) + held.norm2()
    return total
