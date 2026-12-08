def foreach_array_table_kernel(n):
    arr = [3, 11, 7, 19, 2, 13, 5, 17, 23, 29, 31, 37, 41, 43, 47, 53]
    tbl = {
        "alpha": 10, "beta": 20, "gamma": 30, "delta": 40,
        "eps": 50, "zeta": 60, "eta": 70, "theta": 80,
    }
    keys = ["alpha", "beta", "gamma", "delta", "eps", "zeta", "eta", "theta"]
    total = 0
    for i in range(n):
        asum = 0
        for idx, v in enumerate(arr):
            asum = asum + v * (idx + 1)
        arr[i & 15] = (arr[i & 15] + 3) & 255
        total = (total + asum) & 0x3fffffff
        if (i & 3) == 0:
            tsum = 0
            for k, v in tbl.items():
                tsum = tsum + len(k) * 17 + v
            mk = keys[(i >> 2) & 7]
            tbl[mk] = (tbl[mk] + 5) & 511
            total = (total + tsum) & 0x3fffffff
    return total
