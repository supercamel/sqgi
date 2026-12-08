function ini_config_parse_kernel(n) {
    local configs = [
        "# server config\n[server]\nhost = localhost\nport = 8080\n[jit]\nenabled = true\nthreshold = 16\n",
        "[app]\nname = sqgi\n# comment line\nmode = release\n[cache]\nsize = 1024\nttl = 60\n"
    ]
    local total = 0
    for (local i = 0; i < n; i++) {
        local text = configs[i & 1]
        local len = text.len()
        local pos = 0
        local sec = ""
        local entries = 0
        local acc = 0
        while (pos < len) {
            local nl = text.find("\n", pos)
            local end = nl == null ? len : nl
            local a = pos
            while (a < end && text[a] == 32) a++
            local b = end
            while (b > a && text[b - 1] == 32) b--
            if (b > a && text[a] != 35) {
                if (text[a] == 91 && text[b - 1] == 93) {
                    sec = text.slice(a + 1, b - 1)
                } else {
                    local eq = text.find("=", a)
                    if (eq != null && eq < b) {
                        local ke = eq
                        while (ke > a && text[ke - 1] == 32) ke--
                        local vs = eq + 1
                        while (vs < b && text[vs] == 32) vs++
                        local key = text.slice(a, ke)
                        local val = text.slice(vs, b)
                        entries++
                        acc += sec.len() * 3 + key.len() * 5 + val.len() * 7 + key[0] + val[0]
                    }
                }
            }
            pos = end + 1
        }
        total += acc + entries * 11
    }
    return total
}
