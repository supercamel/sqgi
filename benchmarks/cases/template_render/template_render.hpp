#pragma once
#include <string>
#include <unordered_map>

BENCH_NOINLINE Int template_render(Int n) {
    const std::string tmpl = "GET /{{zone}}/{{user}}?role={{role}}&h={{host}}:{{port}}#{{mode}}";
    std::unordered_map<std::string, std::string> ctx = {
        {"zone", "ap-se"}, {"user", "alice"}, {"role", "admin"},
        {"host", "rk3588"}, {"port", "8080"}, {"mode", "fast"},
    };
    const std::string modes[4] = {"fast", "safe", "turbo", "debug"};
    const std::string users[4] = {"alice", "bob", "carol", "dave"};
    Int total = 0;
    const size_t tlen = tmpl.size();
    for (Int i = 0; i < n; ++i) {
        ctx["mode"] = modes[i & 3];
        ctx["user"] = users[(i >> 2) & 3];
        std::string out;
        out.reserve(64);
        size_t pos = 0;
        while (pos < tlen) {
            size_t open = tmpl.find("{{", pos);
            if (open == std::string::npos) {
                out.append(tmpl, pos, tlen - pos);
                break;
            }
            if (open > pos) out.append(tmpl, pos, open - pos);
            size_t close = tmpl.find("}}", open + 2);
            if (close == std::string::npos) {
                out.append(tmpl, open, tlen - open);
                break;
            }
            std::string key = tmpl.substr(open + 2, close - (open + 2));
            auto it = ctx.find(key);
            if (it != ctx.end()) out.append(it->second);
            pos = close + 2;
        }
        size_t olen = out.size();
        total = (total + static_cast<Int>(olen)
            + static_cast<unsigned char>(out[0])
            + static_cast<unsigned char>(out[olen >> 1])
            + static_cast<unsigned char>(out[olen - 1])) & 0x3fffffff;
    }
    return total;
}
