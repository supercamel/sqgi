#pragma once

BENCH_NOINLINE double sensor_bank(Int n) {
    struct Filter {
        double gain, average = 0, deviation = 0;
        explicit Filter(double g) : gain(g) {}
        double observe(double x) {
            double delta = x - average;
            average += delta * gain;
            deviation += (std::fabs(delta) - deviation) * 0.125;
            return average + deviation * 0.5;
        }
    };
    struct Rack {
        Filter a{0.125}, b{0.25}, c{0.5};
        std::vector<Filter *> channels{&a, &b, &c};
        double scanChannels(double x) {
            double total = 0;
            for (auto *filter : channels) total += filter->observe(x);
            return total / channels.size();
        }
    } rack;
    Filter extra(0.0625);
    double total = 0;
    for (Int i = 0; i < n; ++i) {
        if ((i & 255) == 128) rack.channels.push_back(&extra);
        if ((i & 255) == 255) rack.channels.pop_back();
        total += rack.scanChannels((i * 17 & 255) / 32.0);
    }
    return total;
}
