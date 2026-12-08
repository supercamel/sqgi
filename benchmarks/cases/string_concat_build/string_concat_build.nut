function string_concat_build_kernel(n) {
    local frags = ["ab", "cde", "f12", "ghij", "k9", "lmno", "pq34", "rst"]
    local total = 0
    for (local i = 0; i < n; i++) {
        local s = ""
        for (local k = 0; k < 16; k++) {
            s += frags[(i + k) & 7]
        }
        local len = s.len()
        total += len + s[0] + s[len - 1]
    }
    return total
}
