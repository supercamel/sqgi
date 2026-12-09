#pragma once
#include <vector>

namespace oo_particle_ns {
struct Particle {
    double x, y, vx, vy;
    Int life;
    Particle(double x_, double y_, double vx_, double vy_, Int l_)
        : x(x_), y(y_), vx(vx_), vy(vy_), life(l_) {}
    double tick(double dt, Int seed) {
        vy = vy - 0.5 * dt;
        x = x + vx * dt;
        y = y + vy * dt;
        if (y < 0.0) {
            y = -y;
            vy = -vy * 0.75;
        }
        vx = vx * 0.984375;
        life = life - 1;
        if (life <= 0) {
            x = static_cast<double>((seed & 7) - 3) * 0.25;
            y = 1.5;
            vx = static_cast<double>(((seed >> 3) & 7) - 3) * 0.25;
            vy = 0.75;
            life = 12 + (seed & 7);
        }
        return x * x + y * y + vx * vx + vy * vy;
    }
};
} // namespace oo_particle_ns

BENCH_NOINLINE double oo_particle_pool(Int n) {
    std::vector<oo_particle_ns::Particle> pool;
    pool.reserve(16);
    for (Int k = 0; k < 16; ++k) {
        pool.emplace_back(
            static_cast<double>((k & 3) - 1) * 0.5,
            1.0 + static_cast<double>(k & 7) * 0.25,
            static_cast<double>((k & 7) - 3) * 0.125,
            0.5 - static_cast<double>(k & 3) * 0.125,
            8 + (k & 7)
        );
    }
    double total = 0.0;
    for (Int i = 0; i < n; ++i) {
        for (Int k = 0; k < 4; ++k) {
            Int idx = (i * 4 + k) & 15;
            total = total + pool[static_cast<size_t>(idx)].tick(0.0625, i + k) * 0.001;
        }
    }
    return total;
}
