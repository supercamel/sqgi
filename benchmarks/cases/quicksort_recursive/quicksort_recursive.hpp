#pragma once
#include <array>

namespace qsort_rec_ns {
inline void qsort_rec(std::array<Int, 16> &arr, Int lo, Int hi) {
    if (lo >= hi) return;
    Int pivot = arr[static_cast<size_t>((lo + hi) >> 1)];
    Int i = lo, j = hi;
    while (i <= j) {
        while (arr[static_cast<size_t>(i)] < pivot) ++i;
        while (arr[static_cast<size_t>(j)] > pivot) --j;
        if (i <= j) {
            Int t = arr[static_cast<size_t>(i)];
            arr[static_cast<size_t>(i)] = arr[static_cast<size_t>(j)];
            arr[static_cast<size_t>(j)] = t;
            ++i;
            --j;
        }
    }
    if (lo < j) qsort_rec(arr, lo, j);
    if (i < hi) qsort_rec(arr, i, hi);
}
} // namespace qsort_rec_ns

BENCH_NOINLINE Int quicksort_recursive(Int n) {
    std::array<Int, 16> arr;
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        Int s = (i * 37 + 19) & 1023;
        for (size_t k = 0; k < 16; ++k) {
            s = (s * 73 + 41) & 1023;
            arr[k] = s;
        }
        qsort_rec_ns::qsort_rec(arr, 0, 15);
        total = (total + arr[0] + arr[7] * 3 + arr[15] * 7) & 0x3fffffff;
    }
    return total;
}
