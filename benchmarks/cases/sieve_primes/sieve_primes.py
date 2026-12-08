def sieve_primes_kernel(n):
    flags = [0] * 64
    total = 0
    for i in range(n):
        limit = 48 + (i % 17)
        for k in range(limit):
            flags[k] = 1
        flags[0] = 0
        flags[1] = 0
        p = 2
        while p * p < limit:
            if flags[p]:
                m = p * p
                while m < limit:
                    flags[m] = 0
                    m += p
            p += 1
        for k in range(2, limit):
            if flags[k]:
                total += k
    return total
