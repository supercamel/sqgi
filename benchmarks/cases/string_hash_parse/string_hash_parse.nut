function string_hash_parse_kernel(n) {
    local words = ["alpha123", "beta4567", "gamma89", "delta0123", "eps9999", "zeta42", "eta1024", "theta777"]
    local total = 0
    for (local i = 0; i < n; i++) {
        local s = words[i & 7]
        local len = s.len()
        local h = 2166136261
        local num = 0
        for (local k = 0; k < len; k++) {
            local ch = s[k]
            h = ((h ^ ch) * 16777619) & 2147483647
            if (ch >= 48 && ch <= 57) num = num * 10 + (ch - 48)
        }
        total += (h & 65535) + num
    }
    return total
}
