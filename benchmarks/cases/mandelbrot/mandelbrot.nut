function mandelbrot_kernel(n) {
    local total = 0
    for (local i = 0; i < n; i++) {
        local cx = -2.0 + (i % 64) * 0.046875
        local cy = -1.2 + ((i / 64) % 64) * 0.0375
        local zx = 0.0
        local zy = 0.0
        local k = 0
        while (k < 32 && zx * zx + zy * zy <= 4.0) {
            local nx = zx * zx - zy * zy + cx
            zy = 2.0 * zx * zy + cy
            zx = nx
            k++
        }
        total += k
    }
    return total
}
