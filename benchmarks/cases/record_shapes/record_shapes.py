def record_shapes_kernel(n):
    rows = [
        dict(v=1), dict(v=2, tax=3), dict(id=4, v=3), dict(tax=7, v=4, id=1),
        dict(kind=3, id=7, v=5), dict(v=6, kind=2, tax=5), dict(v=7, id=2), dict(id=1, tax=6, v=8)
    ]
    total = 0
    for i in range(n):
        row = rows[(i ^ (i >> 3)) & 7]
        fee = row['tax'] if 'tax' in row else 0
        v = (row['v'] * 3 + fee + i) & 1023
        row['v'] = v
        total = (total + v) & 0x3fffffff
    return total
