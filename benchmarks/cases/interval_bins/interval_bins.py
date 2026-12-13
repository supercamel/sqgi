import math


def interval_bins_kernel(n):
    total = 0.0
    for i in range(n):
        center = ((i * 67 & 2047) - 1024) * 0.03125
        radius = math.sqrt(abs(center) + 0.5)
        lo = math.floor(center - radius)
        hi = math.ceil(center + radius)
        total += (hi - lo) + lo * 0.125
    return total
