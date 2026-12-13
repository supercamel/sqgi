#pragma once

BENCH_NOINLINE Int counter_banks(Int n) {
    struct Bank {
        std::unordered_map<std::string, Int> counts;
        bool enabled;
    };
    Bank left{{{"low",5},{"mid",11},{"high",3}},true};
    Bank right{{{"high",7},{"mid",19},{"low",13}},false};
    Bank *active = &left, *other = &right;
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        if ((i & 15) == 7) std::swap(active, other);
        const Int sample = (i * 37 + total) & 255;
        const std::string key = sample < 40 ? "low" : (sample < 190 ? "mid" : "high");
        const Int delta = (sample & 7) + (active->enabled ? 2 : 1);
        const Int v = (active->counts.at(key) += delta);
        total = (total + v * 5 + other->counts.at(key)) & 65535;
    }
    return total + left.counts.at("mid") * 3 + right.counts.at("high") * 7 + active->counts.at("low");
}
