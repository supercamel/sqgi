def levenshtein_dp_kernel(n):
    prev = [0] * 13
    curr = [0] * 13
    a = [0] * 12
    b = [0] * 12
    total = 0
    for iter_ in range(n):
        for i in range(12):
            a[i] = (iter_ + i * 5) % 6
            b[i] = (iter_ * 3 + i * 7 + 1) % 6
        for j in range(13):
            prev[j] = j
        for i in range(1, 13):
            curr[0] = i
            ai = a[i - 1]
            for j in range(1, 13):
                cost = 0 if ai == b[j - 1] else 1
                d = prev[j] + 1
                ins = curr[j - 1] + 1
                sub = prev[j - 1] + cost
                m = d if d < ins else ins
                if sub < m:
                    m = sub
                curr[j] = m
            for j in range(13):
                prev[j] = curr[j]
        total += prev[12]
    return total
