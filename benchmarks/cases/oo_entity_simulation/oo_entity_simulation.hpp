#pragma once
#include <memory>

namespace oo_entity_ns {
struct Transform2D {
    double x, y, vx, vy;
    Transform2D(double x_, double y_, double vx_, double vy_) : x(x_), y(y_), vx(vx_), vy(vy_) {}
    void apply_impulse(double ax, double ay, double dt) {
        vx = vx + ax * dt;
        vy = vy + ay * dt;
    }
    void integrate(double dt) {
        x = x + vx * dt;
        y = y + vy * dt;
        vx = vx * 0.875 - x * 0.0625;
        vy = vy * 0.875 - y * 0.0625;
    }
    double energy() const {
        return 0.5 * (vx * vx + vy * vy) + 0.25 * (x * x + y * y);
    }
};

struct SimEntity {
    Transform2D body;
    double mass;
    double hp;
    SimEntity(double x, double y, double vx, double vy, double m)
        : body(x, y, vx, vy), mass(m), hp(100.0) {}
    virtual ~SimEntity() = default;
    virtual double step(double dt, double fx, double fy) {
        double inv = 1.0 / mass;
        body.apply_impulse(fx * inv, fy * inv, dt);
        body.integrate(dt);
        return body.energy() * mass;
    }
};

struct DroneEntity final : SimEntity {
    double thrust;
    DroneEntity(double x, double y, double vx, double vy, double m, double t)
        : SimEntity(x, y, vx, vy, m), thrust(t) {}
    double step(double dt, double fx, double fy) override {
        double e = SimEntity::step(dt, fx + thrust, fy - thrust * 0.5);
        hp = hp * 0.9375 + 6.25;
        return e + hp * 0.0625;
    }
};

struct TurretEntity final : SimEntity {
    double shield;
    TurretEntity(double x, double y, double vx, double vy, double m, double s)
        : SimEntity(x, y, vx, vy, m), shield(s) {}
    double step(double dt, double fx, double fy) override {
        double e = SimEntity::step(dt, fx * 0.25, fy * 0.25);
        shield = shield * 0.75 + 12.5;
        return e + shield * 0.03125;
    }
};
} // namespace oo_entity_ns

BENCH_NOINLINE double oo_entity_simulation(Int n) {
    using namespace oo_entity_ns;
    std::vector<std::unique_ptr<SimEntity>> entities;
    entities.reserve(6);
    entities.push_back(std::unique_ptr<SimEntity>(new DroneEntity(1.0, -0.5, 0.25, 0.125, 2.0, 0.5)));
    entities.push_back(std::unique_ptr<SimEntity>(new TurretEntity(-1.5, 0.5, -0.125, 0.25, 4.0, 20.0)));
    entities.push_back(std::unique_ptr<SimEntity>(new DroneEntity(0.5, 1.25, -0.25, -0.125, 1.0, 0.25)));
    entities.push_back(std::unique_ptr<SimEntity>(new TurretEntity(0.25, -1.0, 0.125, -0.25, 2.0, 16.0)));
    entities.push_back(std::unique_ptr<SimEntity>(new DroneEntity(-0.75, 0.75, 0.5, -0.25, 4.0, 0.75)));
    entities.push_back(std::unique_ptr<SimEntity>(new TurretEntity(1.25, 0.25, -0.25, 0.5, 8.0, 24.0)));
    double total = 0.0;
    for (Int i = 0; i < n; ++i) {
        double fx = static_cast<double>((i & 7) - 3) * 0.125;
        double fy = static_cast<double>(((i >> 1) & 7) - 4) * 0.125;
        for (Int k = 0; k < 6; ++k) {
            total = total + entities[static_cast<size_t>(k)]->step(0.125, fx, fy) * 0.001;
        }
    }
    return total;
}
