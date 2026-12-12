import math


class Point:
    def __init__(self, x, y):
        self.x, self.y = x, y

    def toward(self, b, t):
        return Point(self.x + (b.x - self.x) * t, self.y + (b.y - self.y) * t)

    def distance(self, b):
        dx, dy = b.x - self.x, b.y - self.y
        return math.sqrt(dx * dx + dy * dy)


class CubicCurve:
    def __init__(self):
        self.start = Point(0.0, 0.0)
        self.finish = Point(8.0, 1.0)

    def point(self, a, b, t):
        u = self.start.toward(a, t)
        v = a.toward(b, t)
        w = b.toward(self.finish, t)
        return u.toward(v, t).toward(v.toward(w, t), t)

    def measure_arc(self, x, y):
        a, b = Point(x, 4.0), Point(6.0, y)
        prev = self.start
        length = 0.0
        for k in range(1, 17):
            point = self.point(a, b, k / 16)
            length += prev.distance(point)
            prev = point
        return length


def curve_length_kernel(n):
    curve = CubicCurve()
    total = 0.0
    for i in range(n):
        total += curve.measure_arc((i & 127) / 32, (i * 23 & 255) / 32 - 4.0)
    return total
