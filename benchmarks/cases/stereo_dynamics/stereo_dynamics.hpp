#pragma once

BENCH_NOINLINE double stereo_dynamics(Int n) {
    struct Pair {
        double left, right;
        Pair operator+(Pair b) const { return {left + b.left, right + b.right}; }
        Pair operator*(double g) const { return {left * g, right * g}; }
        double power() const { return (left * left + right * right) * 0.5; }
    };
    struct Compressor {
        double envelope = 0;
        Pair compress(Pair pair, double blend = 0.75) {
            double level = std::sqrt(pair.power());
            envelope += (level - envelope) * (level > envelope ? 0.25 : 0.03125);
            Pair wet = pair * (1.0 / (1.0 + envelope));
            return wet * blend + pair * (1.0 - blend);
        }
        double renderStereo(double l, double r) {
            Pair output = compress({l, r});
            return output.left + output.right * 0.5 + envelope;
        }
    } effect;
    double total = 0;
    for (Int i = 0; i < n; ++i) {
        double l = ((i * 13 & 127) - 64) / 64.0;
        double r = ((i * 29 & 255) - 128) / 128.0;
        total += effect.renderStereo(l, r);
    }
    return total;
}
