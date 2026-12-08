def array_append_kernel(n):
    values = []
    for i in range(n):
        values.append(i % 251)
    total = 0
    for i in range(n):
        total = (total + values[i] * ((i % 7) + 1)) % 1000003
    return total + len(values) * 13
