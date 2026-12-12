function persist_poly_ast_setup() {
    local nodes = []
    for (local k = 0; k < 8; k++) {
        if ((k & 1) == 0) nodes.append(OoDynVar((k & 3) + 1))
        else nodes.append(OoDynConst(k * 3 - 7))
    }
    for (local k = 0; k < 7; k++) {
        local a = nodes[k * 2]
        local b = nodes[k * 2 + 1]
        local op = k % 3
        if (op == 0) nodes.append(OoDynAdd(a, b))
        else if (op == 1) nodes.append(OoDynSub(a, b))
        else nodes.append(OoDynMul(a, b))
    }
    return nodes[nodes.len() - 1]
}

function persist_poly_ast_step(root, i) {
    local x = (i & 31) - 8
    return root.eval(x) & 0x3fffffff
}
