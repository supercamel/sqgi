function nbody_step_kernel(n) {
    local px = [0.0, 1.0, -1.0, 0.25]
    local py = [0.0, 0.5, -0.5, 1.25]
    local pz = [0.0, -0.25, 0.75, -0.5]
    local vx = [0.0, -0.1, 0.1, 0.05]
    local vy = [0.0, 0.2, -0.15, -0.05]
    local vz = [0.0, 0.05, -0.05, 0.1]
    local m  = [1.0, 0.25, 0.125, 0.0625]
    for (local s = 0; s < n; s++) {
        for (local i = 0; i < 4; i++) {
            for (local j = i + 1; j < 4; j++) {
                local dx = px[j] - px[i]
                local dy = py[j] - py[i]
                local dz = pz[j] - pz[i]
                local d2 = dx * dx + dy * dy + dz * dz + 0.01
                local inv = 0.005 / (d2 * sqrt(d2))
                local fi = m[j] * inv
                local fj = m[i] * inv
                vx[i] += dx * fi; vy[i] += dy * fi; vz[i] += dz * fi
                vx[j] -= dx * fj; vy[j] -= dy * fj; vz[j] -= dz * fj
            }
        }
        for (local i = 0; i < 4; i++) {
            px[i] += vx[i] * 0.005
            py[i] += vy[i] * 0.005
            pz[i] += vz[i] * 0.005
        }
    }
    local total = 0.0
    for (local i = 0; i < 4; i++) {
        total += px[i] + py[i] * 2.0 + pz[i] * 3.0 + vx[i] * 0.5 + vy[i] * 0.25 + vz[i] * 0.125
    }
    return total
}
