#pragma once

BENCH_NOINLINE double drift_monitor(Int n) {
    struct Monitor {
        bool active = false;
        double offset = 0;
        double previous = 0, variation = 0;
        double observeDrift(double raw) {
            double corrected = previous;
            if (active) corrected = raw - offset;
            double delta = corrected - previous;
            previous = corrected;
            variation += (delta * delta - variation) * 0.125;
            return variation + corrected * 0.25;
        }
    } monitor;
    double total = 0;
    for (Int i = 0; i < n; ++i) {
        if ((i & 31) == 0) {
            monitor.active = !(i & 64);
            if (monitor.active) monitor.offset = (i & 128) * 0.00390625;
        }
        total += monitor.observeDrift(((i * 19 & 127) - 64) * 0.03125);
    }
    return total + monitor.previous;
}
