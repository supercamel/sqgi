def mixed_samples_kernel(n):
    readings = [0] * 64
    total = 0.0
    for i in range(n):
        raw = (i * 37 + 3) & 255
        sample = raw
        if raw < 13:
            sample = None
        elif raw < 85:
            sample = raw * 0.125
        readings[i & 63] = sample
        prev = readings[(i + 17) & 63]
        if prev is not None and sample is not None:
            total += (prev + sample) * 0.5
    return total
