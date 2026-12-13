class TrackPoint:
    def __init__(self):
        self.x = self.y = 0.0

    def travel(self, x, y):
        dx, dy = x - self.x, y - self.y
        if dx < 0.0:
            dx = -dx
        if dy < 0.0:
            dy = -dy
        self.x, self.y = x, y
        return dx + dy


def taxicab_tracks_kernel(n):
    points = [TrackPoint() for _ in range(16)]
    total = 0.0
    for i in range(n):
        k = (i + (i >> 3)) & 15
        x = (((i * 73) & 255) - 128) * 0.125
        y = (((i * 43) & 511) - 256) * 0.0625
        total += points[k].travel(x, y)
    for k, p in enumerate(points):
        total += (k + 1) * (p.x - p.y)
    return total
