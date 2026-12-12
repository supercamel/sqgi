def heat_stencil_kernel(n):
    grid = []
    for j in range(34 * 34):
        grid.append(((j * 37) & 255) * 0.125)
    total = 0.0
    for i in range(n):
        row = (i & 31) + 1
        start = row * 34 + 1 + ((row ^ (i >> 5)) & 1)
        for p in range(start, start + 32, 2):
            v = (grid[p-1] + grid[p+1] + grid[p-34] + grid[p+34]) * 0.25
            grid[p] = v
            total += v
    return total
