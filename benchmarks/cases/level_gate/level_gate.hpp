#pragma once

BENCH_NOINLINE double level_gate(Int n) {
    struct Gate {
        double gain = 0.0;
        Int held = 0;
        double filter(double x) {
            if (x >= 0.875) {
                gain = 1.0;
                held = 3;
            } else if (held > 0) {
                held -= 1;
            } else {
                gain *= 0.75;
            }
            return x * gain + held * 0.0625;
        }
    } channels[4];
    double sum = 0.0;
    for (Int i = 0; i < n; ++i) {
        double x = ((i * 37) & 255) * 0.00390625;
        sum += channels[(i ^ (i >> 4)) & 3].filter(x);
    }
    return sum + channels[0].gain + channels[2].held;
}
