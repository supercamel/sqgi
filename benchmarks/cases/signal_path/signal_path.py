class SignalGain:
    def __init__(self, factor):
        self.factor = factor

    def apply(self, x):
        return (x * self.factor) & 65535


class SignalFold:
    def __init__(self, mask):
        self.mask = mask

    def apply(self, x):
        return x ^ (x >> 5) ^ self.mask


class SignalStage:
    def __init__(self, a, b):
        self.first, self.second = a, b

    def process(self, x):
        return self.second.apply(self.first.apply(x))


def mix_signals(a, b, n):
    total = 0
    for i in range(n):
        sample = (i * 31) & 65535
        total = (total + (a.process(sample) ^ b.process(sample))) & 0x3fffffff
    return total


def signal_path_kernel(n):
    gain, fold = SignalGain(13), SignalFold(217)
    return mix_signals(SignalStage(gain, fold), SignalStage(fold, gain), n)
