#pragma once

BENCH_NOINLINE double lu_solve_4x4(Int n) {
    double m[16], b[4], x[4];
    double total = 0.0;
    for (Int iter = 0; iter < n; ++iter) {
        double shift = static_cast<double>(iter % 11) * 0.05;
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) {
                double val = static_cast<double>(((r + 1) * (c + 2)) % 7) * 0.1 + shift;
                if (r == c) val += 4.0;
                m[r * 4 + c] = val;
            }
            b[r] = static_cast<double>(r + 1) + shift;
        }
        for (int k = 0; k < 4; ++k) {
            double piv = m[k * 4 + k];
            for (int r = k + 1; r < 4; ++r) {
                double factor = m[r * 4 + k] / piv;
                for (int c = k + 1; c < 4; ++c) {
                    m[r * 4 + c] -= factor * m[k * 4 + c];
                }
                b[r] -= factor * b[k];
            }
        }
        for (int r = 3; r >= 0; --r) {
            double s = b[r];
            for (int c = r + 1; c < 4; ++c) s -= m[r * 4 + c] * x[c];
            x[r] = s / m[r * 4 + r];
        }
        total += x[0] + x[1] * 2.0 + x[2] * 3.0 + x[3] * 4.0;
    }
    return total;
}
