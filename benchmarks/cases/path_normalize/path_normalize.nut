function path_normalize_kernel(n) {
    local paths = ["/a/./b/../cat", "/usr//lib/./x", "/../../top/", "/tmp/../a/b/c"]
    local sum = 0
    for (local i = 0; i < n; i++) {
        local s = paths[i & 3]
        local parts = []
        local start = 1
        for (local j = 1; j <= s.len(); j++) {
            if (j < s.len() && s[j] != 47) continue
            local part = s.slice(start, j)
            start = j + 1
            if (part == "..") {
                if (parts.len()) parts.pop()
            } else if (part != "" && part != ".") {
                parts.append(part)
            }
        }
        local path = ""
        foreach (part in parts) path += "/" + part
        sum = (sum + path.len() * 31 + path[path.len()-1]) & 0x3fffffff
    }
    return sum
}
