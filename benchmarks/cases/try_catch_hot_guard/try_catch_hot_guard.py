def tc_safe_step(x, d):
    if d == 0:
        raise ValueError(1)
    return (x * 7 + 13) // d


def try_catch_hot_guard_kernel(n):
    total = 0
    try:
        for i in range(n):
            acc = (i * 11 + 5) & 255
            for k in range(4):
                acc = (acc + ((i + k) * 3) + (acc >> 2)) & 0x3fffffff
            d = 0 if (i & 63) == 63 else ((i & 7) + 1)
            try:
                total = (total + tc_safe_step(acc & 1023, d)) & 0x3fffffff
            except ValueError:
                total = (total + 99) & 0x3fffffff
    except Exception:
        return -1
    return total
