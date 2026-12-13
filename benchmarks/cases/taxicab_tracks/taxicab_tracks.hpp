#pragma once

BENCH_NOINLINE double taxicab_tracks(Int n) {
    struct TrackPoint {
        double x = 0.0, y = 0.0;
        double travel(double nx, double ny) {
            double dx = nx - x, dy = ny - y;
            if (dx < 0.0) dx = -dx;
            if (dy < 0.0) dy = -dy;
            x = nx;
            y = ny;
            return dx + dy;
        }
    };
    std::array<TrackPoint, 16> points{};
    double total = 0.0;
    for (Int i = 0; i < n; ++i) {
        Int k = (i + (i >> 3)) & 15;
        double x = (((i * 73) & 255) - 128) * 0.125;
        double y = (((i * 43) & 511) - 256) * 0.0625;
        total += points[k].travel(x, y);
    }
    for (Int k = 0; k < 16; ++k) total += (k+1) * (points[k].x - points[k].y);
    return total;
}
