#pragma once

BENCH_NOINLINE Int varint_delta(Int n) {
    const std::array<Int, 16> bytes{{2, 5, 128, 1, 145, 9, 0, 191, 203, 3, 64, 128, 128, 128, 1, 17}};
    size_t pos = 0;
    Int value = 0, sum = 0;
    for (Int i = 0; i < n; ++i) {
        Int bits = 0, shift = 0;
        while (true) {
            Int b = bytes[pos++];
            bits |= (b & 127) << shift;
            if (b < 128) break;
            shift += 7;
        }
        if (pos == bytes.size()) pos = 0;
        Int delta = (bits >> 1) ^ -(bits & 1);
        value = (value + delta) & 0xffffff;
        sum = (sum + value) & 0x3fffffff;
    }
    return sum;
}
