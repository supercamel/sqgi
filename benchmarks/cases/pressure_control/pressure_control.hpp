#pragma once

BENCH_NOINLINE double pressure_control(Int n) {
    struct Regulator {
        double position = 0.0;
        double adjust(double target) {
            const double step = target > position ? 0.375 : -0.25;
            position += step;
            return target - position;
        }
    } controller;
    double total = 0.0;
    for (Int i = 0; i < n; ++i) {
        const double target = (((i * 47) ^ (i >> 4)) & 255) * 0.125;
        total += controller.adjust(target);
    }
    return total + controller.position * 3.0;
}
