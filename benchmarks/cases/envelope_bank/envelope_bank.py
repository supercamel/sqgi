class Envelope:
    def __init__(self):
        self.level = 0.0

    def sample(self, x):
        if x < 0.0:
            x = -x
        rate = 0.5 if x > self.level else 0.0625
        self.level += (x - self.level) * rate
        return self.level


class EnvelopeBank:
    def __init__(self):
        self.channels = [Envelope() for _ in range(16)]
        self.gains = [0.25 + (k & 7) * 0.0625 for k in range(16)]

    def frame(self, i):
        peak = 0.0
        for j in range(3):
            k = (i + j * 5) & 15
            x = (((i * 97 + j * 29) & 1023) - 512) * 0.001953125
            y = self.channels[k].sample(x) * self.gains[k]
            if y > peak:
                peak = y
        return peak


def monitor_levels(bank, n):
    total = 0.0
    for i in range(n):
        total += bank.frame(i)
    return total


def envelope_bank_kernel(n):
    bank = EnvelopeBank()
    total = monitor_levels(bank, n)
    for k, channel in enumerate(bank.channels):
        total += (k + 1) * channel.level
    return total
