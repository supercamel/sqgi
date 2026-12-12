import math


class Pose:
    def __init__(self, x, y, c, s):
        self.x, self.y, self.c, self.s = x, y, c, s

    def extend(self, angle, length):
        u, v = math.cos(angle), math.sin(angle)
        c, s = self.c * u - self.s * v, self.s * u + self.c * v
        return Pose(self.x + length * c, self.y + length * s, c, s)

    def error2(self, x, y):
        dx, dy = self.x - x, self.y - y
        return dx * dx + dy * dy


class Joint:
    def __init__(self, length, rate):
        self.length, self.rate, self.angle = length, rate, 0.0

    def turn(self, parent, goal):
        self.angle += (goal - self.angle) * self.rate
        return parent.extend(self.angle, self.length)


class Arm:
    def __init__(self):
        self.origin = Pose(0.0, 0.0, 1.0, 0.0)
        self.shoulder = Joint(2.0, 0.125)
        self.elbow = Joint(1.5, 0.25)
        self.wrist = None
        self.tool = Joint(0.25, 0.5)

    def step_pose(self, x, y):
        a = self.shoulder.turn(self.origin, x)
        b = self.elbow.turn(a, y - self.shoulder.angle)
        c = self.wrist.turn(b, x * y)
        tip = self.tool.turn(c, -self.wrist.angle)
        return tip.error2(3.0 + x, y) + b.error2(2.0, y) * 0.25


def kinematic_arm_kernel(n):
    arm, normal, spare = Arm(), Joint(1.0, 0.25), Joint(0.75, 0.5)
    total = 0.0
    for i in range(n):
        if (i & 127) == 0:
            arm.wrist = spare if i & 128 else normal
        total += arm.step_pose(((i * 7 & 255) - 128) / 128, ((i * 11 & 127) - 64) / 64)
    return total
