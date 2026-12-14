#pragma once

BENCH_NOINLINE Int response_pairs(Int n) {
    struct Field { std::string key; Int value; };
    std::vector<Field> fields;
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        if ((i & 7) == 0) fields.clear();
        fields.push_back({"id", i & 255});
        fields.push_back({"year", 1900 + (i & 127)});
        const auto index = 2 * (i & 7);
        auto &a = fields[index];
        const auto &b = fields[index + 1];
        a.value += 1;
        total = (total * 17 + a.key.size() + a.value * 7 + b.value + fields[0].value) & 65535;
    }
    return total + fields.size();
}
