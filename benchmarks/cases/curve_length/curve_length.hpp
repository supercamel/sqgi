#pragma once

BENCH_NOINLINE double curve_length(Int n) {
    struct Point {
        double x, y;
        Point toward(Point b, double t) const {
            return {x + (b.x - x) * t, y + (b.y - y) * t};
        }
        double distance(Point b) const {
            double dx = b.x - x, dy = b.y - y;
            return std::sqrt(dx * dx + dy * dy);
        }
    };
    struct CubicCurve {
        Point start{0, 0}, finish{8, 1};
        Point point(Point a, Point b, double t) const {
            Point u = start.toward(a, t);
            Point v = a.toward(b, t);
            Point w = b.toward(finish, t);
            return u.toward(v, t).toward(v.toward(w, t), t);
        }
        double measureArc(double x, double y) const {
            Point a{x, 4}, b{6, y};
            Point prev = start;
            double length = 0;
            for (Int k = 1; k <= 16; ++k) {
                Point next = point(a, b, k / 16.0);
                length += prev.distance(next);
                prev = next;
            }
            return length;
        }
    } curve;
    double total = 0;
    for (Int i = 0; i < n; ++i) {
        total += curve.measureArc((i & 127) / 32.0, (i * 23 & 255) / 32.0 - 4.0);
    }
    return total;
}
