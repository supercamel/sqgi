class SampleRange:
    def __init__(self):
        self.low = self.high = 0.0

    def span(self, i):
        value = (((i * 137 + (i >> 3) * 53) & 1023) - 512) * 0.03125
        lo, hi = self.low, self.high
        if (i & 7) == 0:
            lo = hi = value
        if value < lo:
            lo = value
        if value > hi:
            hi = value
        self.low, self.high = lo, hi
        return hi - lo


def segment_bounds_kernel(n):
    state = SampleRange()
    total = 0.0
    for i in range(n):
        total += state.span(i)
    return total + state.low * 2.0 + state.high
