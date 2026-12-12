class Filter:
    def __init__(self, gain):
        self.gain = gain
        self.average = self.deviation = 0.0

    def observe(self, x):
        delta = x - self.average
        self.average += delta * self.gain
        self.deviation += (abs(delta) - self.deviation) * 0.125
        return self.average + self.deviation * 0.5


class Rack:
    def __init__(self):
        self.channels = [Filter(0.125), Filter(0.25), Filter(0.5)]

    def scan_channels(self, x):
        total = 0.0
        for channel in self.channels:
            total += channel.observe(x)
        return total / len(self.channels)


def sensor_bank_kernel(n):
    rack = Rack()
    extra = Filter(0.0625)
    total = 0.0
    for i in range(n):
        if (i & 255) == 128:
            rack.channels.append(extra)
        if (i & 255) == 255:
            rack.channels.pop()
        total += rack.scan_channels((i * 17 & 255) / 32)
    return total
