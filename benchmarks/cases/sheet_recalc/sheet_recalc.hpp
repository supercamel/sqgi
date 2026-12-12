#pragma once

BENCH_NOINLINE Int sheet_recalc(Int n) {
    std::array<Int, 128> values{};
    std::array<bool, 128> queued{};
    Int sum = 0;
    for (Int i = 0; i < n; ++i) {
        Int col = (i * 13) & 31;
        values[col] = (i * 17 + 1) & 255;
        std::vector<Int> work{col};
        for (size_t p = 0; p < work.size(); ++p) {
            Int k = work[p];
            if (k >= 32) {
                Int left = k - 32;
                Int right = (k & 31) == 31 ? left - 31 : left + 1;
                values[k] = (values[left] * 3 + values[right]) & 65535;
                queued[k] = false;
            }
            if (k >= 96) continue;
            Int other = (k & 31) == 0 ? k + 63 : k + 31;
            if (!queued[k+32]) {
                work.push_back(k+32);
                queued[k+32] = true;
            }
            if (!queued[other]) {
                work.push_back(other);
                queued[other] = true;
            }
        }
        sum = (sum + values[96 + col] + values[96 + ((col + 29) & 31)]) & 0x3fffffff;
    }
    return sum;
}
