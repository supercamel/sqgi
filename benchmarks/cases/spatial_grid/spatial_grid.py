def spatial_grid_kernel(n):
    seed = 97
    total = 0
    for i in range(n):
        if (i & 255) == 0:
            cells = [[] for j in range(100)]
        seed = (seed * 25173 + 13849) & 65535
        x = seed >> 9
        y = (seed >> 2) & 127
        cell = 11 + (y >> 4) * 10 + (x >> 4)
        for row in range(cell - 10, cell + 11, 10):
            for j in range(row - 1, row + 2):
                for pt in cells[j]:
                    dx = x - pt['x']
                    dy = y - pt['y']
                    d = dx * dx + dy * dy
                    if d <= 64:
                        total = (total + 65 - d) & 0x3fffffff
        cells[cell].append({'x': x, 'y': y})
    return total
