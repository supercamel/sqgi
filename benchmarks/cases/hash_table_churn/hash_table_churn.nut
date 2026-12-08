function hash_table_churn_kernel(n) {
    local keys = ["k0", "k1", "k2", "k3", "k4", "k5", "k6", "k7"]
    local tbl = {}
    local total = 0
    for (local i = 0; i < n; i++) {
        for (local k = 0; k < 8; k++) {
            local key = keys[(i + k) & 7]
            tbl[key] <- (i + k * 3)
        }
        for (local k = 0; k < 4; k++) {
            local key = keys[(i + k * 2) & 7]
            if (key in tbl) {
                total += tbl[key]
                delete tbl[key]
            }
        }
        total += tbl.len()
    }
    return total
}
