def array_float_kernel(n):
    a, total = [0.5, 1.5, 2.5, 3.5], 0.0
    for i in range(n):
        total += a[i % 4]
    return total
