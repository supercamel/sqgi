#pragma once

BENCH_NOINLINE Int field_copies(Int n) {
    using Field = std::array<Int, 2>;
    std::unordered_map<std::string, Field> cache{{"id", {1,4}}, {"title", {2,16}}, {"year", {3,2}}};
    const std::string names[] = {"id", "year", "title", "other"};
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        if ((i & 31) == 0) cache["title"] = {2, 8 + (i & 63)};
        auto found = cache.find(names[i & 3]);
        auto field = found != cache.end() ? found->second : Field{0,1};
        field[1] += i & 7;
        total = (total * 31 + field[0] + field[1] * 3 + cache.at("title")[1]) & 65535;
    }
    return total;
}
