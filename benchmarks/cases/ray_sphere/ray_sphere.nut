function ray_sphere_kernel(n) {
    local sx = [-1.2, 0.0, 1.3, 0.2]
    local sy = [0.3, -0.4, 0.5, 1.1]
    local sz = [4.0, 3.2, 4.5, 5.0]
    local sr = [0.8, 0.7, 0.9, 0.6]
    local lx = 0.5773502691896258
    local ly = 0.5773502691896258
    local lz = -0.5773502691896258
    local total = 0.0
    for (local i = 0; i < n; i++) {
        local dx = ((i % 23) - 11) * 0.08
        local dy = (((i * 7) % 19) - 9) * 0.08
        local dz = 1.0
        local inv = 1.0 / sqrt(dx * dx + dy * dy + dz * dz)
        dx *= inv; dy *= inv; dz *= inv
        local best_t = 1e9
        local best_s = -1
        for (local s = 0; s < 4; s++) {
            local ocx = -sx[s]
            local ocy = -sy[s]
            local ocz = -sz[s]
            local b = ocx * dx + ocy * dy + ocz * dz
            local c = ocx * ocx + ocy * ocy + ocz * ocz - sr[s] * sr[s]
            local disc = b * b - c
            if (disc > 0.0) {
                local t = -b - sqrt(disc)
                if (t > 0.001 && t < best_t) {
                    best_t = t
                    best_s = s
                }
            }
        }
        if (best_s >= 0) {
            local nx = (dx * best_t - sx[best_s]) / sr[best_s]
            local ny = (dy * best_t - sy[best_s]) / sr[best_s]
            local nz = (dz * best_t - sz[best_s]) / sr[best_s]
            local ndl = nx * lx + ny * ly + nz * lz
            if (ndl > 0.0) total += ndl
            else total += 0.05
        }
    }
    return total
}
