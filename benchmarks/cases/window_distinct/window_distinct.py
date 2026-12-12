def window_distinct_kernel(n):
    window = [0] * 1024
    counts = [0] * 2048
    seed = 71
    distinct = total = 0
    for i in range(n):
        slot = i & 1023
        if i >= 1024:
            old = window[slot]
            counts[old] -= 1
            if counts[old] == 0:
                distinct -= 1
        seed = (seed * 25173 + 13849) & 65535
        key = seed >> 5
        window[slot] = key
        if counts[key] == 0:
            distinct += 1
        counts[key] += 1
        total = (total + distinct) & 0x3fffffff
    return total
