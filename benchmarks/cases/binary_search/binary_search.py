def binary_search_kernel(n):
    arr = [k * 7 + (k >> 1) for k in range(64)]
    total = 0
    for i in range(n):
        for q in range(16):
            target = (i * 13 + q * 29) % 480
            lo = 0
            hi = 63
            found = -1
            while lo <= hi:
                mid = (lo + hi) >> 1
                v = arr[mid]
                if v == target:
                    found = mid
                    break
                elif v < target:
                    lo = mid + 1
                else:
                    hi = mid - 1
            total += found + 1
    return total
