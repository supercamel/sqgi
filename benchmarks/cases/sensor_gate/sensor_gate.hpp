#pragma once

namespace sensor_gate_workload {
struct Gate {
    Int limit, reset;
    Int sample(Int value) const {
        if (value >= limit) return value;
        return reset;
    }
};

inline Int filter(Gate &gate, Int n) {
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        Int x = ((i * 13) & 127) - 64;
        Int y = gate.sample(x);
        gate.limit = ((y * 3 + i) & 63) - 32;
        total = (total + y) & 0x3fffffff;
    }
    return total;
}
}

BENCH_NOINLINE Int sensor_gate(Int n) {
    sensor_gate_workload::Gate gate{0, -9};
    return sensor_gate_workload::filter(gate, n);
}
