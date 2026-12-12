import math


class Pair:
    def __init__(self, left, right):
        self.left, self.right = left, right

    def __add__(self, other):
        return Pair(self.left + other.left, self.right + other.right)

    def __mul__(self, gain):
        return Pair(self.left * gain, self.right * gain)

    def power(self):
        return (self.left * self.left + self.right * self.right) * 0.5


class Compressor:
    def __init__(self):
        self.envelope = 0.0

    def compress(self, pair, blend=0.75):
        level = math.sqrt(pair.power())
        self.envelope += (level - self.envelope) * (0.25 if level > self.envelope else 0.03125)
        wet = pair * (1.0 / (1.0 + self.envelope))
        return wet * blend + pair * (1.0 - blend)

    def render_stereo(self, left, right):
        output = self.compress(Pair(left, right))
        return output.left + output.right * 0.5 + self.envelope


def stereo_dynamics_kernel(n):
    effect = Compressor()
    total = 0.0
    for i in range(n):
        left = ((i * 13 & 127) - 64) / 64
        right = ((i * 29 & 255) - 128) / 128
        total += effect.render_stereo(left, right)
    return total
