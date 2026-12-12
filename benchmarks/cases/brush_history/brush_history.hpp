#pragma once

BENCH_NOINLINE double brush_history(Int n) {
    struct Sample {
        double x, y, pressure;
        Sample smooth(double u, double v, double p) const {
            return {x + (u - x) * 0.25, y + (v - y) * 0.25, pressure + (p - pressure) * 0.5};
        }
    };
    struct Segment { Sample start, finish; };
    struct Stroke {
        Sample last{};
        Segment sampleBrush(double x, double y, double p) {
            Sample prev = last;
            last = prev.smooth(x, y, p);
            return {prev, last};
        }
    } brush;
    std::array<Sample, 8> history;
    history.fill(brush.last);
    double total = 0;
    for (Int i = 0; i < n; ++i) {
        Segment segment = brush.sampleBrush((i & 63) / 4.0, (i * 7 & 127) / 8.0, (i & 15) / 16.0);
        Sample old = history[i & 7];
        history[i & 7] = segment.finish;
        total += (segment.finish.x - old.x) * segment.start.pressure + old.y * segment.finish.pressure;
    }
    return total;
}
