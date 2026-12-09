def template_render_kernel(n):
    tmpl = "GET /{{zone}}/{{user}}?role={{role}}&h={{host}}:{{port}}#{{mode}}"
    ctx = {
        "zone": "ap-se",
        "user": "alice",
        "role": "admin",
        "host": "rk3588",
        "port": "8080",
        "mode": "fast",
    }
    modes = ["fast", "safe", "turbo", "debug"]
    users = ["alice", "bob", "carol", "dave"]
    total = 0
    tlen = len(tmpl)
    for i in range(n):
        ctx["mode"] = modes[i & 3]
        ctx["user"] = users[(i >> 2) & 3]
        parts = []
        pos = 0
        while pos < tlen:
            open_idx = tmpl.find("{{", pos)
            if open_idx < 0:
                parts.append(tmpl[pos:])
                break
            if open_idx > pos:
                parts.append(tmpl[pos:open_idx])
            close_idx = tmpl.find("}}", open_idx + 2)
            if close_idx < 0:
                parts.append(tmpl[open_idx:])
                break
            key = tmpl[open_idx + 2:close_idx]
            if key in ctx:
                parts.append(ctx[key])
            pos = close_idx + 2
        out = "".join(parts)
        olen = len(out)
        total = (total + olen + ord(out[0]) + ord(out[olen >> 1]) + ord(out[olen - 1])) & 0x3fffffff
    return total
