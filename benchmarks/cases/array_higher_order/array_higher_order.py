from functools import reduce


def array_higher_order_kernel(n):
    data = [k * 4 + (k & 1) * 3 + 2 for k in range(16)]
    total = 0
    for i in range(n):
        data[i & 15] = (i * 17 + 8) & 127
        filtered = [val for idx, val in enumerate(data) if ((val + idx) & 1) == 0]
        mapped = list(map(lambda val: val * 3 + 1, filtered))
        s = reduce(lambda prev, cur: (prev + cur) & 0x3fffffff, mapped, 0)
        total = (total + s) & 0x3fffffff
    return total
