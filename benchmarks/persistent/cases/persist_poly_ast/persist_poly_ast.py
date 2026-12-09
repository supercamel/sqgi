class PersistAst:
    def eval(self, x): return 0
class PersistConst(PersistAst):
    __slots__ = ("v",)
    def __init__(self, v): self.v = v
    def eval(self, x): return self.v
class PersistVar(PersistAst):
    __slots__ = ("s",)
    def __init__(self, s): self.s = s
    def eval(self, x): return x * self.s
class PersistAdd(PersistAst):
    __slots__ = ("l", "r")
    def __init__(self, l, r): self.l = l; self.r = r
    def eval(self, x): return self.l.eval(x) + self.r.eval(x)
class PersistSub(PersistAst):
    __slots__ = ("l", "r")
    def __init__(self, l, r): self.l = l; self.r = r
    def eval(self, x): return self.l.eval(x) - self.r.eval(x)
class PersistMul(PersistAst):
    __slots__ = ("l", "r")
    def __init__(self, l, r): self.l = l; self.r = r
    def eval(self, x): return (self.l.eval(x) * self.r.eval(x)) & 0x3fffffff

def persist_poly_ast_setup():
    nodes = []
    for k in range(8):
        if (k & 1) == 0: nodes.append(PersistVar((k & 3) + 1))
        else: nodes.append(PersistConst(k * 3 - 7))
    for k in range(7):
        a = nodes[k * 2]; b = nodes[k * 2 + 1]; op = k % 3
        if op == 0: nodes.append(PersistAdd(a, b))
        elif op == 1: nodes.append(PersistSub(a, b))
        else: nodes.append(PersistMul(a, b))
    return nodes[-1]

def persist_poly_ast_step(root, i):
    x = (i & 31) - 8
    return root.eval(x) & 0x3fffffff
