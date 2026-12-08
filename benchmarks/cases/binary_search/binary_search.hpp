#pragma once

BENCH_NOINLINE Int binary_search(Int n) {
    Int arr[64];
    for (int k = 0; k < 64; ++k) arr[k] = k * 7 + (k >> 1);
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        for (int q = 0; q < 16; ++q) {
            Int target = (i * 13 + q * 29) % 480;
            int lo = 0, hi = 63, found = -1;
            while (lo <= hi) {
                int mid = (lo + hi) >> 1;
                Int v = arr[mid];
                if (v == target) { found = mid; break; }
                else if (v < target) lo = mid + 1;
                else hi = mid - 1;
            }
            total += found + 1;
        }
    }
    return total;
}
