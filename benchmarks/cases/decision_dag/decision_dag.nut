// Cross-linked decisions share descendants. Each visit changes the score
// seen by later paths, including paths that reach a node from another parent.
class DecisionNode {
    bit = 0
    score = 0
    low = null
    high = null
    constructor(k) { this.bit = 1 << (k & 7); this.score = k + 3 }
    function classify(x) {
        local node = this
        local result = 0
        while (node != null) {
            node.score = (node.score * 3 + x) & 255
            result += node.score
            node = (x & node.bit) == 0 ? node.low : node.high
        }
        return result
    }
}

function classify_values(root, n) {
    local total = 0
    for (local i = 0; i < n; ++i)
        total = (total + root.classify((i * 37 + (i >> 4)) & 255)) & 0x3fffffff
    return total
}

function decision_dag_kernel(n) {
    local nodes = []
    for (local k = 0; k < 19; ++k) {
        local node = DecisionNode(k)
        if (k >= 2) node.low = nodes[k - 2]
        if (k >= 3) node.high = nodes[k - 3]
        nodes.append(node)
    }
    local score = classify_values(nodes[18], n)
    foreach (k, node in nodes) score += (k + 1) * node.score
    return score
}
