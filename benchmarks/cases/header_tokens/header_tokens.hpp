#pragma once

BENCH_NOINLINE Int header_tokens(Int n) {
    std::array<bool,127> allowed;
    allowed.fill(true);
    allowed[58] = false;
    auto accepts = [&](const std::string &s) {
        for (unsigned char c : s) if (c < 33 || c > 126 || !allowed[c]) return false;
        return true;
    };
    const std::string names[] = {"Accept", "Host", "Bad Name", "Cache-Control",
                                 "X:Id", "\tA", {"Date\0X",6}, "X-Test"};
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        if ((i & 31) == 0) allowed[45] = !allowed[45];
        const auto &name = names[(i * 5) & 7];
        total = (total * 33 + (accepts(name) ? name.size() : 17) + (i & 3)) & 65535;
    }
    return total;
}
