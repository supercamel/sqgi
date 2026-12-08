def gen_filtered_seq(seed, count):
    x = seed & 1023
    for k in range(count):
        x = (x * 13 + 7) & 1023
        if (x & 1) == 0:
            yield (x >> 1) + k
        else:
            yield x * 3 + 1


def generator_stream_kernel(n):
    total = 0
    for i in range(n):
        acc = 0
        for v in gen_filtered_seq(i * 5 + 3, 8):
            acc = (acc + v) & 0x3fffffff
        total = (total + acc) & 0x3fffffff
    return total
