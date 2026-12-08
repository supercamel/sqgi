inline Int mergesort_int(Int n) {
    constexpr Int N = 64;
    Int a[64], tmp[64];
    Int total = 0;
    for (Int i = 0; i < n; i++) {
        Int x = (i * 1103515245LL + 12345LL) & 0x7fffffffLL;
        for (Int k = 0; k < N; k++) {
            x = (x * 1103515245LL + 12345LL) & 0x7fffffffLL;
            a[k] = x & 4095;
        }
        for (Int width = 1; width < N; width *= 2) {
            for (Int left = 0; left < N; left += width * 2) {
                Int mid = left + width < N ? left + width : N;
                Int right = left + width * 2 < N ? left + width * 2 : N;
                Int l = left, r = mid, o = left;
                while (l < mid && r < right) {
                    if (a[l] <= a[r]) tmp[o++] = a[l++];
                    else tmp[o++] = a[r++];
                }
                while (l < mid) tmp[o++] = a[l++];
                while (r < right) tmp[o++] = a[r++];
                for (Int k = left; k < right; k++) a[k] = tmp[k];
            }
        }
        total += a[0] + a[31] * 3 + a[63] * 5;
    }
    return total;
}
