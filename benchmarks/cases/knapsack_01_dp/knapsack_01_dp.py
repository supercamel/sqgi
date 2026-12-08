def knapsack_01_dp_kernel(n):
    CAP = 48
    dp = [0] * 49
    total = 0
    for i in range(n):
        for c in range(CAP + 1):
            dp[c] = 0
        for item in range(16):
            wt = ((item * 5 + i) & 15) + 2
            val = ((item * 11 + 7) & 31) + 5
            for c in range(CAP, wt - 1, -1):
                cand = dp[c - wt] + val
                if cand > dp[c]:
                    dp[c] = cand
        total += dp[CAP]
    return total
