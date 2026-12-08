def gcd_collatz_kernel(n):
    total = 0
    for i in range(n):
        a = 1000 + i * 7
        b = 357 + (i % 97) * 13
        while b != 0:
            t = a % b
            a = b
            b = t
        x = 1 + (i % 127) + (a % 16)
        steps = 0
        while x > 1:
            if x % 2 == 0:
                x = x // 2
            else:
                x = x * 3 + 1
            steps += 1
        total += a + steps
    return total
