import math


class RayDirection:
    def __init__(self, x, y):
        self.x, self.y = x, y

    def __sub__(self, b):
        return RayDirection(self.x - b.x, self.y - b.y)

    def __mul__(self, k):
        return RayDirection(self.x * k, self.y * k)

    def dot(self, b):
        return self.x * b.x + self.y * b.y

    def bounce(self, normal, restitution=1.0):
        return self - normal * ((1.0 + restitution) * self.dot(normal))

    def reflect_ray(self, x, y):
        first = self.bounce(RayDirection(x, y))
        second = first.bounce(RayDirection(-y, x), 0.75)
        return second.dot(self) + first.dot(second) * 0.25


def ray_reflect_kernel(n):
    total = 0.0
    for i in range(n):
        ray = RayDirection(((i * 13 & 255) - 128) * 0.015625, (i & 63) * 0.03125)
        a = (i * 31 & 127) * 0.0078125
        scale = 1.0 / math.sqrt(a * a + 1.0)
        total += ray.reflect_ray(a * scale, scale)
    return total
