def mergesort_int_kernel(n):
    N = 64
    a = [0] * 64
    tmp = [0] * 64
    total = 0
    for i in range(n):
        x = (i * 1103515245 + 12345) & 0x7fffffff
        for k in range(N):
            x = (x * 1103515245 + 12345) & 0x7fffffff
            a[k] = x & 4095
        width = 1
        while width < N:
            left = 0
            while left < N:
                mid = left + width
                if mid > N:
                    mid = N
                right = left + width * 2
                if right > N:
                    right = N
                l = left
                r = mid
                o = left
                while l < mid and r < right:
                    if a[l] <= a[r]:
                        tmp[o] = a[l]
                        l += 1
                    else:
                        tmp[o] = a[r]
                        r += 1
                    o += 1
                while l < mid:
                    tmp[o] = a[l]
                    l += 1
                    o += 1
                while r < right:
                    tmp[o] = a[r]
                    r += 1
                    o += 1
                for k in range(left, right):
                    a[k] = tmp[k]
                left += width * 2
            width *= 2
        total += a[0] + a[31] * 3 + a[63] * 5
    return total
