def lu_solve_4x4_kernel(n):
    m = [0.0] * 16
    b = [0.0] * 4
    x = [0.0] * 4
    total = 0.0
    for iter_ in range(n):
        shift = (iter_ % 11) * 0.05
        for r in range(4):
            for c in range(4):
                val = (((r + 1) * (c + 2)) % 7) * 0.1 + shift
                if r == c:
                    val += 4.0
                m[r * 4 + c] = val
            b[r] = (r + 1) + shift
        for k in range(4):
            piv = m[k * 4 + k]
            for r in range(k + 1, 4):
                factor = m[r * 4 + k] / piv
                for c in range(k + 1, 4):
                    m[r * 4 + c] -= factor * m[k * 4 + c]
                b[r] -= factor * b[k]
        for r in range(3, -1, -1):
            s = b[r]
            for c in range(r + 1, 4):
                s -= m[r * 4 + c] * x[c]
            x[r] = s / m[r * 4 + r]
        total += x[0] + x[1] * 2.0 + x[2] * 3.0 + x[3] * 4.0
    return total
