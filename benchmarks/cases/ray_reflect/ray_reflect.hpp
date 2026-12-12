#pragma once

BENCH_NOINLINE double ray_reflect(Int n) {
    struct Direction {
        double x, y;
        Direction operator-(Direction b) const { return {x - b.x, y - b.y}; }
        Direction operator*(double k) const { return {x * k, y * k}; }
        double dot(Direction b) const { return x * b.x + y * b.y; }
        Direction bounce(Direction normal, double restitution = 1) const {
            return *this - normal * ((1 + restitution) * dot(normal));
        }
        double reflectRay(double u, double v) const {
            auto first = bounce({u, v});
            auto second = first.bounce({-v, u}, 0.75);
            return second.dot(*this) + first.dot(second) * 0.25;
        }
    };
    double total = 0;
    for (Int i = 0; i < n; ++i) {
        Direction ray{((i * 13 & 255) - 128) * 0.015625, (i & 63) * 0.03125};
        double a = (i * 31 & 127) * 0.0078125;
        double scale = 1 / std::sqrt(a * a + 1);
        total += ray.reflectRay(a * scale, scale);
    }
    return total;
}
