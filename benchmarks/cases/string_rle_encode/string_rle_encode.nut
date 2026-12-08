function string_rle_encode_kernel(n) {
    local inputs = [
        "aaabbbbbccdddddeeeffggggg",
        "zzzzzyyyyxxxwwvvuuuuutttt",
        "aabbaabbaabbaabbaabb",
        "mmmmmmmnnnnnnnnooooooo"
    ]
    local total = 0
    for (local i = 0; i < n; i++) {
        local s = inputs[i & 3]
        local len = s.len()
        local out = ""
        local k = 0
        while (k < len) {
            local ch = s[k]
            local run = 1
            while (k + run < len && s[k + run] == ch) run++
            out += s.slice(k, k + 1) + run.tostring()
            k += run
        }
        total += out.len() * 7 + out[0] + out[out.len() - 1]
    }
    return total
}
