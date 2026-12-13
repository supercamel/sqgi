def rolling_power_kernel(n):
    ring = [0.0] * 128
    power = total = 0.0
    for i in range(n):
        k = i & 127
        sample = ((((i * 71) ^ (i >> 4)) & 511) - 256) * 0.015625
        power -= ring[k]
        ring[k] = sample * sample
        power += ring[k]
        total += power * ((i & 3) + 1)
    return total + power
