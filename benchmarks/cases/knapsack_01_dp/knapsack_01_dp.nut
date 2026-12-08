function knapsack_01_dp_kernel(n) {
    local CAP = 48
    local dp = array(49, 0)
    local total = 0
    for (local i = 0; i < n; i++) {
        for (local c = 0; c <= CAP; c++) dp[c] = 0
        for (local item = 0; item < 16; item++) {
            local wt = ((item * 5 + i) & 15) + 2
            local val = ((item * 11 + 7) & 31) + 5
            for (local c = CAP; c >= wt; c--) {
                local cand = dp[c - wt] + val
                if (cand > dp[c]) dp[c] = cand
            }
        }
        total += dp[CAP]
    }
    return total
}
