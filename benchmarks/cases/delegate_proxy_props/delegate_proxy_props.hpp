#pragma once
#include <array>
#include <cstring>

namespace delegate_proxy_ns {
struct Config {
    Int mult, bias, shift;
};
struct VirtualProps {
    std::array<Int, 3> data;
    VirtualProps(Int a, Int b, Int c) : data{{a, b, c}} {}
    Int get(const char *k) const {
        if (k[0] == 'x' && k[1] == '\0') return data[0];
        if (k[0] == 'y' && k[1] == '\0') return data[1];
        if (k[0] == 'z' && k[1] == '\0') return data[2];
        if (std::strcmp(k, "sum") == 0) return data[0] + data[1] + data[2];
        return 0;
    }
    void set(const char *k, Int v) {
        if (k[0] == 'x' && k[1] == '\0') data[0] = v;
        else if (k[0] == 'y' && k[1] == '\0') data[1] = v;
        else if (k[0] == 'z' && k[1] == '\0') data[2] = v;
    }
};
} // namespace delegate_proxy_ns

BENCH_NOINLINE Int delegate_proxy_props(Int n) {
    delegate_proxy_ns::Config cfg = {3, 7, 2};
    delegate_proxy_ns::VirtualProps p(1, 2, 3);
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        Int m = cfg.mult;
        Int b = cfg.bias;
        Int sh = cfg.shift;
        p.set("x", (p.get("x") + m + (i & 7)) & 255);
        p.set("y", (p.get("y") + b + ((i >> 2) & 7)) & 255);
        p.set("z", (p.get("z") + (p.get("x") >> sh)) & 255);
        total = (total + p.get("sum")) & 0x3fffffff;
    }
    return total;
}
