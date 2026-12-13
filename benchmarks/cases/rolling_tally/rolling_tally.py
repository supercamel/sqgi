def rolling_tally_kernel(n):
    value = 13

    def credit(x):
        nonlocal value
        value += x

    def charge(x):
        nonlocal value
        value = (value - x) & 65535
        return value

    total = 0
    for i in range(n):
        credit((i * 7) & 31)
        if i & 4:
            credit(3)
        total += charge((i * 11) & 31)
    return total + value
