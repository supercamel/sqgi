#pragma once

namespace gen_stream_ns {
struct FilteredSeq {
    Int x, k, count;
    FilteredSeq(Int seed, Int c) : x(seed & 1023), k(0), count(c) {}
    bool next(Int &out) {
        if (k >= count) return false;
        x = (x * 13 + 7) & 1023;
        if ((x & 1) == 0) out = (x >> 1) + k;
        else out = x * 3 + 1;
        ++k;
        return true;
    }
};
} // namespace gen_stream_ns

BENCH_NOINLINE Int generator_stream(Int n) {
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        gen_stream_ns::FilteredSeq gen(i * 5 + 3, 8);
        Int acc = 0, v = 0;
        while (gen.next(v)) {
            acc = (acc + v) & 0x3fffffff;
        }
        total = (total + acc) & 0x3fffffff;
    }
    return total;
}
