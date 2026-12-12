def sparse_matvec_kernel(n):
    offsets = [0]
    cols, weights, x = [], [], []
    for j in range(2048):
        x.append(((j * 47) & 255) * 0.0625)
    for r in range(512):
        for k in range((r & 15) + 1):
            cols.append((r * 61 + k * 307) & 2047)
            weights.append((((r + k * 11) & 31) - 15) * 0.125)
        offsets.append(len(cols))
    total = 0.0
    for i in range(n):
        r = i & 511
        shift = i >> 9
        dot = 0.0
        for k in range(offsets[r], offsets[r + 1]):
            dot += weights[k] * x[(cols[k] + shift) & 2047]
        total += dot
    return total
