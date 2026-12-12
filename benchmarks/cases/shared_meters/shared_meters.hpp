#pragma once

namespace shared_meters_workload {
struct Meter {
    Int value;
    void push(Int x) { value = (value * 5 + x) & 65535; }
};
struct Port {
    Meter *meter;
    void send(Int x) { meter->push(x); }
};

inline Int poll_meters(Port &a, Port &b, Int n) {
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        a.send(i & 31);
        b.send((i >> 3) & 7);
        total = (total + a.meter->value * 3 + b.meter->value) & 0x3fffffff;
    }
    return total;
}
}

BENCH_NOINLINE Int shared_meters(Int n) {
    using namespace shared_meters_workload;
    Meter x{7}, y{31};
    Port a{&x}, b{&y};
    Int half = n >> 1;
    Int first = poll_meters(a, b, half);
    b.meter = &x;
    Int second = poll_meters(a, b, n - half);
    return (first + second + x.value + 7 * y.value) & 0x3fffffff;
}
