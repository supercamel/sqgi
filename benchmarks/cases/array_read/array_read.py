def array_read_kernel(n):
    a, total = [1, 2, 3, 4], 0
    for i in range(n):
        total += a[i % 4]
    return total
