class PersistAst { function eval(x) { return 0 } }
class PersistConst extends PersistAst {
    v = 0
    constructor(v) { this.v = v }
    function eval(x) { return this.v }
}
class PersistVar extends PersistAst {
    s = 1
    constructor(s) { this.s = s }
    function eval(x) { return x * this.s }
}
class PersistAdd extends PersistAst {
    l = null; r = null
    constructor(l, r) { this.l = l; this.r = r }
    function eval(x) { return this.l.eval(x) + this.r.eval(x) }
}
class PersistSub extends PersistAst {
    l = null; r = null
    constructor(l, r) { this.l = l; this.r = r }
    function eval(x) { return this.l.eval(x) - this.r.eval(x) }
}
class PersistMul extends PersistAst {
    l = null; r = null
    constructor(l, r) { this.l = l; this.r = r }
    function eval(x) { return (this.l.eval(x) * this.r.eval(x)) & 0x3fffffff }
}

function persist_poly_ast_setup() {
    local nodes = []
    for (local k = 0; k < 8; k++) {
        if ((k & 1) == 0) nodes.append(PersistVar((k & 3) + 1))
        else nodes.append(PersistConst(k * 3 - 7))
    }
    for (local k = 0; k < 7; k++) {
        local a = nodes[k * 2]
        local b = nodes[k * 2 + 1]
        local op = k % 3
        if (op == 0) nodes.append(PersistAdd(a, b))
        else if (op == 1) nodes.append(PersistSub(a, b))
        else nodes.append(PersistMul(a, b))
    }
    return nodes[nodes.len() - 1]
}

function persist_poly_ast_step(root, i) {
    local x = (i & 31) - 8
    return root.eval(x) & 0x3fffffff
}
