class OoShape:
    def area(self):
        return 0.0

    def perimeter(self):
        return 0.0

    def scale(self, f):
        pass


class OoCircle(OoShape):
    def __init__(self, r):
        self.r = r

    def area(self):
        return 3.141592653589793 * self.r * self.r

    def perimeter(self):
        return 6.283185307179586 * self.r

    def scale(self, f):
        self.r = self.r * f


class OoRect(OoShape):
    def __init__(self, w, h):
        self.w = w
        self.h = h

    def area(self):
        return self.w * self.h

    def perimeter(self):
        return 2.0 * (self.w + self.h)

    def scale(self, f):
        self.w = self.w * f
        self.h = self.h * f


class OoTriangle(OoShape):
    def __init__(self, b, h, side):
        self.b = b
        self.h = h
        self.side = side

    def area(self):
        return 0.5 * self.b * self.h

    def perimeter(self):
        return self.b + 2.0 * self.side

    def scale(self, f):
        self.b = self.b * f
        self.h = self.h * f
        self.side = self.side * f


class OoCapsule(OoShape):
    def __init__(self, r, len_):
        self.r = r
        self.len = len_

    def area(self):
        return 3.141592653589793 * self.r * self.r + 2.0 * self.r * self.len

    def perimeter(self):
        return 6.283185307179586 * self.r + 2.0 * self.len

    def scale(self, f):
        self.r = self.r * f
        self.len = self.len * f


def oo_shapes_polymorphic_kernel(n):
    shapes = [
        OoCircle(1.5),
        OoRect(2.0, 3.5),
        OoTriangle(4.0, 2.5, 3.0),
        OoCapsule(1.0, 4.0),
        OoCircle(2.25),
        OoRect(1.5, 2.0),
        OoTriangle(3.0, 2.0, 2.5),
        OoCapsule(0.75, 3.0),
    ]
    total = 0.0
    for i in range(n):
        base = (i & 1) * 4
        for k in range(4):
            s = shapes[base + k]
            total = total + s.area() * 0.001 + s.perimeter() * 0.0005
        target = shapes[i & 7]
        target.scale(2.0 if (i & 8) == 0 else 0.5)
    return total
