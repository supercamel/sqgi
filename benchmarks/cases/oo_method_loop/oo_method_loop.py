class OoFieldSolver:
    def __init__(self, alpha):
        self.data = [float(i - 7) * 0.25 for i in range(16)]
        self.alpha = alpha
        self.bias = 0.0625

    def advance(self, inject):
        acc = 0.0
        prev = self.data[15]
        for k in range(16):
            cur = self.data[k]
            nxt = self.data[(k + 1) & 15]
            v = cur + self.alpha * (prev + nxt - 2.0 * cur) + self.bias
            v = v * 0.9375
            self.data[k] = v
            prev = cur
            acc = acc + v
        self.data[0] = self.data[0] + inject
        return acc


def oo_method_loop_kernel(n):
    solver = OoFieldSolver(0.125)
    total = 0.0
    for i in range(n):
        inj = float((i & 7) - 3) * 0.0625
        total = total + solver.advance(inj) * 0.001
    return total
