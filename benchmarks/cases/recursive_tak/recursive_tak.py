def tak_rec(x, y, z):
    if y >= x:
        return z
    return tak_rec(tak_rec(x - 1, y, z), tak_rec(y - 1, z, x), tak_rec(z - 1, x, y))


def recursive_tak_kernel(n):
    total = 0
    for i in range(n):
        total += tak_rec(6 + (i % 3), 3, 0)
    return total
