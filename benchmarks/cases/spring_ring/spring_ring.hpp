#pragma once

BENCH_NOINLINE double spring_ring(Int n) {
    struct Vec {
        double x, y;
        Vec plus(Vec v) const { return {x + v.x, y + v.y}; }
        Vec minus(Vec v) const { return {x - v.x, y - v.y}; }
        Vec scale(double k) const { return {x * k, y * k}; }
        double norm2() const { return x * x + y * y; }
    };
    struct Node {
        Vec pos{}, vel{};
        double advance(Vec force) {
            vel = vel.scale(0.875).plus(force).minus(pos.scale(0.03125));
            pos = pos.plus(vel);
            return vel.norm2() + pos.norm2() * 0.03125;
        }
        double coupleNodes(Node &other, double x, double y) {
            Vec pull = other.pos.minus(pos).scale(0.0625);
            double first = advance(pull.plus({x, y}));
            return first * 0.25 + other.advance(pull.scale(-1.0));
        }
    };
    std::array<Node, 4> nodes{};
    Vec held = nodes[0].pos;
    double total = 0;
    for (Int i = 0; i < n; ++i) {
        Node &a = nodes[i & 3], &b = (i & 31) == 31 ? a : nodes[(i + 1) & 3];
        if ((i & 15) == 0) held = a.pos;
        double x = ((i * 13 & 63) - 31) / 512.0, y = ((i * 29 & 127) - 63) / 1024.0;
        total += a.coupleNodes(b, x, y) + held.norm2();
    }
    return total;
}
