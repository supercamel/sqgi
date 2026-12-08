import math

def ray_sphere_kernel(n):
    sx = [-1.2, 0.0, 1.3, 0.2]
    sy = [0.3, -0.4, 0.5, 1.1]
    sz = [4.0, 3.2, 4.5, 5.0]
    sr = [0.8, 0.7, 0.9, 0.6]
    lx = 0.5773502691896258
    ly = 0.5773502691896258
    lz = -0.5773502691896258
    total = 0.0
    for i in range(n):
        dx = ((i % 23) - 11) * 0.08
        dy = (((i * 7) % 19) - 9) * 0.08
        dz = 1.0
        inv = 1.0 / math.sqrt(dx * dx + dy * dy + dz * dz)
        dx *= inv
        dy *= inv
        dz *= inv
        best_t = 1e9
        best_s = -1
        for s in range(4):
            ocx = -sx[s]
            ocy = -sy[s]
            ocz = -sz[s]
            b = ocx * dx + ocy * dy + ocz * dz
            c = ocx * ocx + ocy * ocy + ocz * ocz - sr[s] * sr[s]
            disc = b * b - c
            if disc > 0.0:
                t = -b - math.sqrt(disc)
                if 0.001 < t < best_t:
                    best_t = t
                    best_s = s
        if best_s >= 0:
            nx = (dx * best_t - sx[best_s]) / sr[best_s]
            ny = (dy * best_t - sy[best_s]) / sr[best_s]
            nz = (dz * best_t - sz[best_s]) / sr[best_s]
            ndl = nx * lx + ny * ly + nz * lz
            total += ndl if ndl > 0.0 else 0.05
    return total
