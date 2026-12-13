def counter_banks_kernel(n):
    left = dict(low=5, mid=11, high=3, enabled=True)
    right = dict(high=7, mid=19, low=13, enabled=False)
    active, other, total = left, right, 0
    for i in range(n):
        if i & 15 == 7:
            active, other = other, active
        sample = (i * 37 + total) & 255
        key = 'low' if sample < 40 else ('mid' if sample < 190 else 'high')
        delta = (sample & 7) + (2 if active['enabled'] else 1)
        active[key] += delta
        total = (total + active[key] * 5 + other[key]) & 65535
    return total + left['mid'] * 3 + right['high'] * 7 + active['low']
