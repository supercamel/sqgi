def sheet_recalc_kernel(n):
    values = [0] * 128
    queued = [False] * 128
    total = 0
    for i in range(n):
        col = (i * 13) & 31
        values[col] = (i * 17 + 1) & 255
        work = [col]
        p = 0
        while p < len(work):
            k = work[p]
            p += 1
            if k >= 32:
                left = k - 32
                right = left - 31 if (k & 31) == 31 else left + 1
                values[k] = (values[left] * 3 + values[right]) & 65535
                queued[k] = False
            if k >= 96:
                continue
            other = k + 63 if (k & 31) == 0 else k + 31
            if not queued[k+32]:
                work.append(k+32)
                queued[k+32] = True
            if not queued[other]:
                work.append(other)
                queued[other] = True
        total = (total + values[96 + col] + values[96 + ((col + 29) & 31)]) & 0x3fffffff
    return total
