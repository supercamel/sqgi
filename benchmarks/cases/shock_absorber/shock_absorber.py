def absorb_shock(level, reading):
    if reading < -7:
        return level * 0.625 + reading * 0.375
    if reading > 11:
        return level * 0.75 + reading * 0.25
    return level * 0.875


def shock_absorber_kernel(n):
    samples = [((i * 29 + (i >> 2)) & 63) - 32 for i in range(256)]
    width = len(samples)
    level, total = 0.25, 0.0
    for i in range(n):
        level = absorb_shock(level, samples[i % width])
        total += level * level
    return total + level
