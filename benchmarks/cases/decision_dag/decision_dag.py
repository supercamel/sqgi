class DecisionNode:
    def __init__(self, k):
        self.bit = 1 << (k & 7)
        self.score = k + 3
        self.low = self.high = None

    def classify(self, x):
        node = self
        result = 0
        while node is not None:
            node.score = (node.score * 3 + x) & 255
            result += node.score
            node = node.low if (x & node.bit) == 0 else node.high
        return result


def classify_values(root, n):
    total = 0
    for i in range(n):
        total = (total + root.classify((i * 37 + (i >> 4)) & 255)) & 0x3fffffff
    return total


def decision_dag_kernel(n):
    nodes = []
    for k in range(19):
        node = DecisionNode(k)
        if k >= 2:
            node.low = nodes[k - 2]
        if k >= 3:
            node.high = nodes[k - 3]
        nodes.append(node)
    score = classify_values(nodes[18], n)
    return score + sum((k + 1) * node.score for k, node in enumerate(nodes))
