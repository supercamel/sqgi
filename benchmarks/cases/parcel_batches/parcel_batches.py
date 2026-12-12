class PlainWrap:
    def packed(self, mass):
        return mass + 0.125


class PaddedWrap:
    def packed(self, mass):
        return mass * 1.125 + 0.25


class Batch:
    def __init__(self, weight, count):
        self.weight, self.count = weight, count

    def score(self):
        return self.weight + self.count * 0.5


class Line:
    def __init__(self):
        self.wrap = None
        self.last = Batch(0.0, 0.0)
        self.weight = self.count = 0.0

    def pack_batch(self, mass):
        self.count += 1.0
        self.weight += self.wrap.packed(mass)
        batch = Batch(self.weight, self.count)
        if batch.weight >= 16.0:
            self.last = batch
            self.weight = self.count = 0.0
        return batch.score() + self.last.score() * 0.125


def parcel_batches_kernel(n):
    line, plain, padded = Line(), PlainWrap(), PaddedWrap()
    total = 0.0
    for i in range(n):
        if (i & 63) == 0:
            line.wrap = padded if i & 64 else plain
        total += line.pack_batch(0.25 + (i * 17 & 63) / 16)
    return total + line.weight + line.count
