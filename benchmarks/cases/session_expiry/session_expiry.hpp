#pragma once

BENCH_NOINLINE Int session_expiry(Int n) {
    std::unordered_map<std::string, Int> pending, closed;
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        const auto id = "client/" + std::to_string((i * 41 + (i >> 3)) & 255);
        auto it = pending.find(id);
        if (it != pending.end()) {
            if ((i & 3) == 0) {
                const Int hits = it->second;
                pending.erase(it);
                closed[id] = hits;
                total = (total + 17 * hits) & 0x3fffffff;
            } else {
                ++it->second;
            }
        } else {
            pending[id] = 1;
            auto last = closed.find(id);
            if (last != closed.end()) total = (total + last->second) & 0x3fffffff;
        }
    }
    return total + 257 * Int(pending.size()) + Int(closed.size());
}
