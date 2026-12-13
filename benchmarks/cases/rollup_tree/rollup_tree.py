class RollupNode:
    def __init__(self, weight, children):
        self.weight = weight
        self.children = children
        self.last = 0.0

    def rollup(self, x):
        subtotal = x * self.weight + self.last * 0.125
        self.last = x
        for j, child in enumerate(self.children):
            subtotal += child.rollup(x + j + 1)
        return subtotal


def rollup_tree_kernel(n):
    groups = []
    for j in range(1, 4):
        leaves = [RollupNode(0.25 * (k + 1), []) for k in range(j)]
        groups.append(RollupNode(-0.5 * j, leaves))
    root = RollupNode(0.75, groups)
    total = 0.0
    for i in range(n):
        total += root.rollup(((i * 7) & 31) * 0.25 - 4.0)
    return total
