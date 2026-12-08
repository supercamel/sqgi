def table_nested_index_kernel(n):
    keys = ["red", "green", "blue", "gold", "cyan", "lime", "pink", "gray"]
    index = {}
    for ki, k in enumerate(keys):
        bucket = []
        for j in range(6):
            bucket.append((ki * 13 + j * 7 + 1) & 127)
        index[k] = bucket
    total = 0
    for i in range(n):
        k = keys[(i * 3 + 1) & 7]
        b = index[k]
        s = 0
        for v in b:
            s = s + v
        b[i % 6] = (b[i % 6] + (i & 15)) & 255
        total = (total + s) & 0x3fffffff
    return total
