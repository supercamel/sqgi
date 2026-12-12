#pragma once

BENCH_NOINLINE Int trigram_rank(Int n) {
    const std::string text = "the river turns and the road turns with it as the river runs under the road";
    std::unordered_map<std::string, Int> counts;
    Int cursor = 0, peak = 0, score = 0;
    for (Int i = 0; i < n; ++i) {
        const auto gram = text.substr(cursor, 3);
        const Int count = ++counts[gram];
        if (count > peak) peak = count;
        score = (score + (peak - count) * (cursor + 1)) & 0x3fffffff;
        if (++cursor + 2 == Int(text.size())) cursor = 0;
    }
    return score + Int(counts.size()) * peak;
}
