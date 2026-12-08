def scalar_step(acc, a, b):
    # Python % floors; SQGI and JavaScript truncate. Negative accumulators
    # occur in the long benchmark, so preserve their signed remainder exactly.
    value = acc * 33 + a * 17 - b * 9 + 97
    return value % 1000003 if value >= 0 else -((-value) % 1000003)


def direct_call_kernel(n):
    acc = 7
    for i in range(n):
        acc = scalar_step(acc, i % 251, i % 127)
    return acc
