class OoDynAst:
    def eval(self, x):
        return 0


class OoDynConst(OoDynAst):
    def __init__(self, v):
        self.v = v

    def eval(self, x):
        return self.v


class OoDynVar(OoDynAst):
    def __init__(self, s):
        self.s = s

    def eval(self, x):
        return x * self.s


class OoDynAdd(OoDynAst):
    def __init__(self, l, r):
        self.l = l
        self.r = r

    def eval(self, x):
        return self.l.eval(x) + self.r.eval(x)


class OoDynSub(OoDynAst):
    def __init__(self, l, r):
        self.l = l
        self.r = r

    def eval(self, x):
        return self.l.eval(x) - self.r.eval(x)


class OoDynMul(OoDynAst):
    def __init__(self, l, r):
        self.l = l
        self.r = r

    def eval(self, x):
        return (self.l.eval(x) * self.r.eval(x)) & 0x3fffffff


def oo_dynamic_ast_kernel(n):
    nodes = []
    for k in range(8):
        if (k & 1) == 0:
            nodes.append(OoDynVar((k & 3) + 1))
        else:
            nodes.append(OoDynConst(k * 3 - 7))
    for k in range(7):
        a = nodes[k * 2]
        b = nodes[k * 2 + 1]
        op = k % 3
        if op == 0:
            nodes.append(OoDynAdd(a, b))
        elif op == 1:
            nodes.append(OoDynSub(a, b))
        else:
            nodes.append(OoDynMul(a, b))
    root = nodes[-1]
    total = 0
    for i in range(n):
        x = (i & 31) - 8
        total = (total + root.eval(x)) & 0x3fffffff
    return total
