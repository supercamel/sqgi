class DecayBin:
    def __init__(self):
        self.level = 0

    def feed(self, amount):
        self.level = (self.level * 15 + amount) >> 4
        return self.level

    def decay(self):
        self.level -= self.level >> 3
        return self.level


def sample_bins(bins, i):
    after = bins[(i * 5) & 7].feed((i * 29) & 1023)
    return after - bins[(i >> 2) & 7].decay()


def accumulate_bins(bins, sample, n):
    score = 0
    for i in range(n):
        score = (score + sample(bins, i)) & 0x3fffffff
    return score


def histogram_decay_kernel(n):
    bins = [DecayBin() for _ in range(8)]
    score = accumulate_bins(bins, sample_bins, n)
    return score + sum(b.level for b in bins)
