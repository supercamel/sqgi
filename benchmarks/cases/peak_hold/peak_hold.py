class PeakSample:
    def __init__(self, x, t):
        self.level, self.tick = x, t

    def value_at(self, t):
        return self.level - (t - self.tick) * 0.03125


class PeakTracker:
    def __init__(self):
        self.peak = PeakSample(0.0, 0)

    def accept(self, x, t):
        sample = PeakSample(x, t)
        if sample.level > self.peak.value_at(t):
            self.peak = sample
        return self.peak


def peak_hold_kernel(n):
    tracker = PeakTracker()
    held, total = tracker.peak, 0.0
    for i in range(n):
        if (i & 63) == 0:
            held = tracker.peak
        sample = tracker.accept((((i * 53) ^ (i >> 3)) & 511) * 0.015625, i)
        total += sample.value_at(i) - held.value_at(i) * 0.25
    return total + tracker.peak.level + held.tick * 0.125
