class RollupNode {
    weight = 0.0
    last = 0.0
    children = null
    constructor(w, nodes) {
        this.weight = w
        this.children = nodes
    }
    function rollup(x) {
        local subtotal = x * this.weight + this.last * 0.125
        this.last = x
        local count = this.children.len()
        for (local j = 0; j < count; ++j)
            subtotal += this.children[j].rollup(x + j + 1)
        return subtotal
    }
}

function rollup_tree_kernel(n) {
    local groups = []
    for (local j = 1; j <= 3; ++j) {
        local leaves = []
        for (local k = 0; k < j; ++k)
            leaves.append(RollupNode(0.25 * (k + 1), []))
        groups.append(RollupNode(-0.5 * j, leaves))
    }
    local root = RollupNode(0.75, groups)
    local total = 0.0
    for (local i = 0; i < n; ++i)
        total += root.rollup(((i * 7) & 31) * 0.25 - 4.0)
    return total
}
