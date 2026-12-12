#pragma once

BENCH_NOINLINE Int union_find(Int n) {
    std::array<Int, 256> parent{}, size{};
    Int seed = 19, sum = 0;
    for (Int i = 0; i < n; ++i) {
        if ((i & 511) == 0) {
            for (Int j = 0; j < 256; ++j) {
                parent[j] = j;
                size[j] = 1;
            }
        }
        seed = (seed * 25173 + 13849) & 65535;
        Int a = seed >> 8, b = seed & 255;
        while (parent[a] != a) {
            parent[a] = parent[parent[a]];
            a = parent[a];
        }
        while (parent[b] != b) {
            parent[b] = parent[parent[b]];
            b = parent[b];
        }
        if (size[a] < size[b]) std::swap(a, b);
        if (a != b) {
            parent[b] = a;
            size[a] += size[b];
        }
        sum = (sum + a * 3 + size[a]) & 0x3fffffff;
    }
    return sum;
}
