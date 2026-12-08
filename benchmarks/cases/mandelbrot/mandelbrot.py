def mandelbrot_kernel(n):
    total = 0
    for i in range(n):
        cx = -2.0 + (i % 64) * 0.046875
        cy = -1.2 + ((i // 64) % 64) * 0.0375
        zx = 0.0
        zy = 0.0
        k = 0
        while k < 32 and zx * zx + zy * zy <= 4.0:
            nx = zx * zx - zy * zy + cx
            zy = 2.0 * zx * zy + cy
            zx = nx
            k += 1
        total += k
    return total
