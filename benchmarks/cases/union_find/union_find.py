def union_find_kernel(n):
    parent, size = [0] * 256, [0] * 256
    seed = 19
    total = 0
    for i in range(n):
        if (i & 511) == 0:
            for j in range(256):
                parent[j] = j
                size[j] = 1
        seed = (seed * 25173 + 13849) & 65535
        a, b = seed >> 8, seed & 255
        while parent[a] != a:
            parent[a] = parent[parent[a]]
            a = parent[a]
        while parent[b] != b:
            parent[b] = parent[parent[b]]
            b = parent[b]
        if size[a] < size[b]:
            a, b = b, a
        if a != b:
            parent[b] = a
            size[a] += size[b]
        total = (total + a * 3 + size[a]) & 0x3fffffff
    return total
