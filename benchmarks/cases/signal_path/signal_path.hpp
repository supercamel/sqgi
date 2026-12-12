#pragma once

namespace signal_path_workload {
struct Gain {
    Int factor;
    Int apply(Int x) const { return (x * factor) & 65535; }
};
struct Fold {
    Int mask;
    Int apply(Int x) const { return x ^ (x >> 5) ^ mask; }
};
template<class A, class B> struct Stage {
    const A &first;
    const B &second;
    Int process(Int x) const { return second.apply(first.apply(x)); }
};

inline Int mix_signals(const Stage<Gain, Fold> &a, const Stage<Fold, Gain> &b, Int n) {
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        Int sample = (i * 31) & 65535;
        total = (total + (a.process(sample) ^ b.process(sample))) & 0x3fffffff;
    }
    return total;
}
}

BENCH_NOINLINE Int signal_path(Int n) {
    using namespace signal_path_workload;
    Gain gain{13};
    Fold fold{217};
    return mix_signals({gain, fold}, {fold, gain}, n);
}
