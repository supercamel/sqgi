#pragma once
#include <memory>

namespace oo_shapes_ns {
struct Shape {
    virtual ~Shape() = default;
    virtual double area() const = 0;
    virtual double perimeter() const = 0;
    virtual void scale(double f) = 0;
};

struct Circle final : Shape {
    double r;
    explicit Circle(double r_) : r(r_) {}
    double area() const override { return 3.141592653589793 * r * r; }
    double perimeter() const override { return 6.283185307179586 * r; }
    void scale(double f) override { r = r * f; }
};

struct Rect final : Shape {
    double w, h;
    Rect(double w_, double h_) : w(w_), h(h_) {}
    double area() const override { return w * h; }
    double perimeter() const override { return 2.0 * (w + h); }
    void scale(double f) override { w = w * f; h = h * f; }
};

struct Triangle final : Shape {
    double b, h, side;
    Triangle(double b_, double h_, double s_) : b(b_), h(h_), side(s_) {}
    double area() const override { return 0.5 * b * h; }
    double perimeter() const override { return b + 2.0 * side; }
    void scale(double f) override { b = b * f; h = h * f; side = side * f; }
};

struct Capsule final : Shape {
    double r, len;
    Capsule(double r_, double l_) : r(r_), len(l_) {}
    double area() const override { return 3.141592653589793 * r * r + 2.0 * r * len; }
    double perimeter() const override { return 6.283185307179586 * r + 2.0 * len; }
    void scale(double f) override { r = r * f; len = len * f; }
};
} // namespace oo_shapes_ns

BENCH_NOINLINE double oo_shapes_polymorphic(Int n) {
    using namespace oo_shapes_ns;
    std::vector<std::unique_ptr<Shape>> shapes;
    shapes.reserve(8);
    shapes.push_back(std::unique_ptr<Shape>(new Circle(1.5)));
    shapes.push_back(std::unique_ptr<Shape>(new Rect(2.0, 3.5)));
    shapes.push_back(std::unique_ptr<Shape>(new Triangle(4.0, 2.5, 3.0)));
    shapes.push_back(std::unique_ptr<Shape>(new Capsule(1.0, 4.0)));
    shapes.push_back(std::unique_ptr<Shape>(new Circle(2.25)));
    shapes.push_back(std::unique_ptr<Shape>(new Rect(1.5, 2.0)));
    shapes.push_back(std::unique_ptr<Shape>(new Triangle(3.0, 2.0, 2.5)));
    shapes.push_back(std::unique_ptr<Shape>(new Capsule(0.75, 3.0)));
    double total = 0.0;
    for (Int i = 0; i < n; ++i) {
        Int base = (i & 1) * 4;
        for (Int k = 0; k < 4; ++k) {
            Shape *s = shapes[static_cast<size_t>(base + k)].get();
            total = total + s->area() * 0.001 + s->perimeter() * 0.0005;
        }
        shapes[static_cast<size_t>(i & 7)]->scale((i & 8) == 0 ? 2.0 : 0.5);
    }
    return total;
}
