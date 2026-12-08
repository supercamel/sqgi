def numeric_loop_kernel(n):
    acc = 13
    for i in range(n):
        acc = (acc + (i % 997) * 31 + (acc % 17) * 7 + 11) % 1000000007
    return acc
