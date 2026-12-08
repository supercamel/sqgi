function lu_solve_4x4_kernel(n) {
    local m = array(16, 0.0)
    local b = array(4, 0.0)
    local x = array(4, 0.0)
    local total = 0.0
    for (local iter = 0; iter < n; iter++) {
        local shift = (iter % 11) * 0.05
        for (local r = 0; r < 4; r++) {
            for (local c = 0; c < 4; c++) {
                local val = ((r + 1) * (c + 2) % 7).tofloat() * 0.1 + shift
                if (r == c) val += 4.0
                m[r * 4 + c] = val
            }
            b[r] = (r + 1).tofloat() + shift
        }
        for (local k = 0; k < 4; k++) {
            local piv = m[k * 4 + k]
            for (local r = k + 1; r < 4; r++) {
                local factor = m[r * 4 + k] / piv
                for (local c = k + 1; c < 4; c++) {
                    m[r * 4 + c] = m[r * 4 + c] - factor * m[k * 4 + c]
                }
                b[r] = b[r] - factor * b[k]
            }
        }
        for (local r = 3; r >= 0; r--) {
            local s = b[r]
            for (local c = r + 1; c < 4; c++) s -= m[r * 4 + c] * x[c]
            x[r] = s / m[r * 4 + r]
        }
        total += x[0] + x[1] * 2.0 + x[2] * 3.0 + x[3] * 4.0
    }
    return total
}
