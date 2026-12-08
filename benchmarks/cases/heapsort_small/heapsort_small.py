def heapsort_small_kernel(n):
    a = [0] * 32
    seed = 13579
    total = 0
    for _ in range(n):
        for k in range(32):
            seed = (seed * 1103515245 + 12345) & 0x7FFFFFFF
            a[k] = seed % 10000
        for start in range(15, -1, -1):
            root = start
            while root * 2 + 1 < 32:
                child = root * 2 + 1
                if child + 1 < 32 and a[child] < a[child + 1]:
                    child += 1
                if a[root] < a[child]:
                    a[root], a[child] = a[child], a[root]
                    root = child
                else:
                    break
        for end in range(31, 0, -1):
            a[end], a[0] = a[0], a[end]
            root = 0
            while root * 2 + 1 < end:
                child = root * 2 + 1
                if child + 1 < end and a[child] < a[child + 1]:
                    child += 1
                if a[root] < a[child]:
                    a[root], a[child] = a[child], a[root]
                    root = child
                else:
                    break
        total += a[0] + a[15] * 3 + a[31] * 7
    return total
