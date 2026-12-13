class MixChannel:
    def __init__(self, gain):
        self.gain = gain
        self.previous = 0.0

    def sample(self, x):
        y = x * self.gain + self.previous * 0.25
        self.previous = x
        return y


class MixBus:
    def __init__(self):
        self.channels = [MixChannel(g) for g in (0.5, 1.25, 0.75, -0.25)]

    def mix_pair(self, i, x):
        a = self.channels[i & 3].sample(x)
        b = self.channels[(i >> 2) & 3].sample(x - 0.5)
        return a * 0.75 + b


def channel_mix_kernel(n):
    bus = MixBus()
    total = 0.0
    for i in range(n):
        total += bus.mix_pair(i, ((i * 13) & 63) - 32)
    return total
