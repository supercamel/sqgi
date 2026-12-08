function levenshtein_dp_kernel(n) {
    local prev = array(13, 0)
    local curr = array(13, 0)
    local a = array(12, 0)
    local b = array(12, 0)
    local total = 0
    for (local iter = 0; iter < n; iter++) {
        for (local i = 0; i < 12; i++) {
            a[i] = (iter + i * 5) % 6
            b[i] = (iter * 3 + i * 7 + 1) % 6
        }
        for (local j = 0; j <= 12; j++) prev[j] = j
        for (local i = 1; i <= 12; i++) {
            curr[0] = i
            local ai = a[i - 1]
            for (local j = 1; j <= 12; j++) {
                local cost = ai == b[j - 1] ? 0 : 1
                local del = prev[j] + 1
                local ins = curr[j - 1] + 1
                local sub = prev[j - 1] + cost
                local m = del < ins ? del : ins
                if (sub < m) m = sub
                curr[j] = m
            }
            for (local j = 0; j <= 12; j++) prev[j] = curr[j]
        }
        total += prev[12]
    }
    return total
}
