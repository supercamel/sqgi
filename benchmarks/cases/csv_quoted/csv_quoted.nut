function csv_quoted_kernel(n) {
    // Count decoded field contents, including escaped quotes and embedded commas.
    local rows = ["17,\"red, blue\",9", "5,,alpha,2", "\"x\"\"y\",6,\"end\"", "8,\"\",,32,"]
    local sum = 0
    for (local i = 0; i < n; i++) {
        local s = rows[i & 3]
        local quoted = false
        local field = 1
        for (local j = 0; j < s.len(); j++) {
            local c = s[j]
            if (c == 34) {
                if (quoted && j + 1 < s.len() && s[j+1] == 34) {
                    j++
                } else {
                    quoted = !quoted
                    continue
                }
            } else if (c == 44 && !quoted) {
                field++
                continue
            }
            sum += field * c
        }
        sum = (sum + field) & 0x3fffffff
    }
    return sum
}
