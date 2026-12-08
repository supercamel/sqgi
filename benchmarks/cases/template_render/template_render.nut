function template_render_kernel(n) {
    local tmpl = "GET /{{zone}}/{{user}}?role={{role}}&h={{host}}:{{port}}#{{mode}}"
    local ctx = {
        zone = "ap-se",
        user = "alice",
        role = "admin",
        host = "rk3588",
        port = "8080",
        mode = "fast"
    }
    local modes = ["fast", "safe", "turbo", "debug"]
    local users = ["alice", "bob", "carol", "dave"]
    local total = 0
    local tlen = tmpl.len()
    for (local i = 0; i < n; i++) {
        ctx["mode"] = modes[i & 3]
        ctx["user"] = users[(i >> 2) & 3]
        local out = ""
        local pos = 0
        while (pos < tlen) {
            local open = tmpl.find("{{", pos)
            if (open == null) {
                out = out + tmpl.slice(pos)
                break
            }
            if (open > pos) out = out + tmpl.slice(pos, open)
            local close = tmpl.find("}}", open + 2)
            if (close == null) {
                out = out + tmpl.slice(open)
                break
            }
            local key = tmpl.slice(open + 2, close)
            if (key in ctx) out = out + ctx[key]
            pos = close + 2
        }
        local olen = out.len()
        total = (total + olen + out[0] + out[olen >> 1] + out[olen - 1]) & 0x3fffffff
    }
    return total
}
