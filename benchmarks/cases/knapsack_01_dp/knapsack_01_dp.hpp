inline Int knapsack_01_dp(Int n) {
    constexpr Int CAP = 48;
    Int dp[49];
    Int total = 0;
    for (Int i = 0; i < n; i++) {
        for (Int c = 0; c <= CAP; c++) dp[c] = 0;
        for (Int item = 0; item < 16; item++) {
            Int wt = ((item * 5 + i) & 15) + 2;
            Int val = ((item * 11 + 7) & 31) + 5;
            for (Int c = CAP; c >= wt; c--) {
                Int cand = dp[c - wt] + val;
                if (cand > dp[c]) dp[c] = cand;
            }
        }
        total += dp[CAP];
    }
    return total;
}
