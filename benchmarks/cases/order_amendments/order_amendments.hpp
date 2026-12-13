#pragma once

BENCH_NOINLINE Int order_amendments(Int n) {
    std::unordered_map<Int, Int> orders;
    Int settled = 0;
    for (Int i = 0; i < n; ++i) {
        const Int id = (i * 47) % 251 - 125;
        const Int units = (i * 13) % 31 + 1;
        auto it = orders.find(id);
        if (it == orders.end()) {
            orders.emplace(id, units);
        } else if (i % 5 == 0) {
            settled += it->second;
            orders.erase(it);
        } else {
            it->second += units;
        }
    }
    for (Int id = -125; id <= 125; ++id) {
        auto it = orders.find(id);
        if (it != orders.end()) settled += (id + 126) * it->second;
    }
    return settled;
}
