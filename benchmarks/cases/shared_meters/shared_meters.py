class BatchMeter:
    def __init__(self, seed):
        self.value = seed

    def push(self, x):
        self.value = (self.value * 5 + x) & 65535


class MeterPort:
    def __init__(self, meter):
        self.meter = meter

    def send(self, x):
        self.meter.push(x)


def poll_meters(a, b, n):
    total = 0
    for i in range(n):
        a.send(i & 31)
        b.send((i >> 3) & 7)
        total = (total + a.meter.value * 3 + b.meter.value) & 0x3fffffff
    return total


def shared_meters_kernel(n):
    x, y = BatchMeter(7), BatchMeter(31)
    a, b = MeterPort(x), MeterPort(y)
    half = n >> 1
    first = poll_meters(a, b, half)
    b.meter = x
    return (first + poll_meters(a, b, n - half) + x.value + 7 * y.value) & 0x3fffffff
