from functools import reduce


def burst_gate_kernel(n):
    samples = [0] * 8

    def keep(index, value):
        return value > index + 8

    def combine(acc, value):
        return (acc * 17 + value) & 4095

    total = 0
    for i in range(n):
        samples[i & 7] = ((total + i * 13) & 31) if i & 16 else 0
        active = [value for k, value in enumerate(samples) if keep(k, value)]
        code = reduce(combine, active, 23)
        total = (total + code) & 0x3fffffff
    return total
