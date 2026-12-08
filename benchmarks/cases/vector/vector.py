class Vec3:
    # Fixed fields correspond to the Squirrel class and stable JS shape.
    __slots__ = ('values',)

    def __init__(self, x=0.0, y=0.0, z=0.0):
        self.values = [x, y, z]

    def get(self, i):
        return self.values[i]

    def set(self, i, value):
        self.values[i] = value
        return value

    def __add__(self, other):
        return Vec3(self.values[0] + other.values[0], self.values[1] + other.values[1], self.values[2] + other.values[2])

    def __sub__(self, other):
        return Vec3(self.values[0] - other.values[0], self.values[1] - other.values[1], self.values[2] - other.values[2])

    def __mul__(self, scalar):
        return Vec3(self.values[0] * scalar, self.values[1] * scalar, self.values[2] * scalar)

    def dot(self, other):
        return self.values[0] * other.values[0] + self.values[1] * other.values[1] + self.values[2] * other.values[2]

    def cross(self, other):
        return Vec3(self.values[1] * other.values[2] - self.values[2] * other.values[1],
                    self.values[2] * other.values[0] - self.values[0] * other.values[2],
                    self.values[0] * other.values[1] - self.values[1] * other.values[0])


def vector_kernel(n):
    pos, vel, axis = Vec3(1.0, -2.0, 0.5), Vec3(0.125, -0.250, 0.375), Vec3(0.25, 0.5, -0.75)
    checksum = 0.0
    for i in range(n):
        wind = Vec3(((i % 11) - 5.0) * 0.01, ((i % 7) - 3.0) * 0.02, ((i % 5) - 2.0) * 0.015)
        force = vel.cross(axis) + wind - pos * 0.0125
        pos = pos + force * 0.05
        vel = vel + pos.cross(force) * 0.0025
        idx = i % 3
        next_index = (idx + 1) % 3
        pos.set(next_index, pos.get(next_index) * 0.75 + pos.get(idx) * 0.125)
        checksum = checksum + pos.dot(vel) * 0.0001
    return pos.dot(vel) + checksum
