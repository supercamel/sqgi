def transfer_units(bins, n):
    total = 0
    for i in range(n):
        a, b = bins[i & 15], bins[(i >> 2) & 15]
        units = (a['stock'] >> 3) & 7
        a['stock'] -= units
        b['stock'] += units
        total = (total + a['stock'] * 7 + b['stock']) & 0x3fffffff
    return total


def bin_transfer_kernel(n):
    bins = [dict(stock=k * 13 + 41) for k in range(16)]
    bins[13] = bins[2]
    score = transfer_units(bins, n)
    return score + sum((k + 1) * b['stock'] for k, b in enumerate(bins))
