def array_write_kernel(n):
    values = [0, 0, 0, 0, 0, 0, 0, 0]
    for i in range(n):
        slot = i % 8
        values[slot] = (values[slot] + i * 5 + slot) % 1000003
    total = 0
    for i in range(8):
        total = (total + values[i] * (i + 3)) % 1000003
    return total
