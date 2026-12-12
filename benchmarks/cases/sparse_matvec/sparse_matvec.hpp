#pragma once

BENCH_NOINLINE double sparse_matvec(Int n) {
    std::vector<Int> offsets{0}, cols;
    std::vector<double> weights, x;
    for (Int j = 0; j < 2048; ++j) x.push_back(((j * 47) & 255) * 0.0625);
    for (Int r = 0; r < 512; ++r) {
        for (Int k = 0; k <= (r & 15); ++k) {
            cols.push_back((r * 61 + k * 307) & 2047);
            weights.push_back((((r + k * 11) & 31) - 15) * 0.125);
        }
        offsets.push_back(cols.size());
    }
    double sum = 0;
    for (Int i = 0; i < n; ++i) {
        Int r = i & 511, shift = i >> 9;
        double dot = 0;
        for (Int k = offsets[r]; k < offsets[r + 1]; ++k) {
            dot += weights[k] * x[(cols[k] + shift) & 2047];
        }
        sum += dot;
    }
    return sum;
}
