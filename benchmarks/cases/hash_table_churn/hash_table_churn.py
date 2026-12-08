def hash_table_churn_kernel(n):
    keys = ['k0', 'k1', 'k2', 'k3', 'k4', 'k5', 'k6', 'k7']
    tbl = {}
    total = 0
    for i in range(n):
        for k in range(8):
            key = keys[(i + k) & 7]
            tbl[key] = i + k * 3
        for k in range(4):
            key = keys[(i + k * 2) & 7]
            if key in tbl:
                total += tbl[key]
                del tbl[key]
        total += len(tbl)
    return total
