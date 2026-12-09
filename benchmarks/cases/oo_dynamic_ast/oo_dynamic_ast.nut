class OoDynAst {
    function eval(x) { return 0 }
}
class OoDynConst extends OoDynAst {
    v = 0
    constructor(v) { this.v = v }
    function eval(x) { return this.v }
}
class OoDynVar extends OoDynAst {
    s = 1
    constructor(s) { this.s = s }
    function eval(x) { return x * this.s }
}
class OoDynAdd extends OoDynAst {
    l = null; r = null
    constructor(l, r) { this.l = l; this.r = r }
    function eval(x) { return this.l.eval(x) + this.r.eval(x) }
}
class OoDynSub extends OoDynAst {
    l = null; r = null
    constructor(l, r) { this.l = l; this.r = r }
    function eval(x) { return this.l.eval(x) - this.r.eval(x) }
}
class OoDynMul extends OoDynAst {
    l = null; r = null
    constructor(l, r) { this.l = l; this.r = r }
    function eval(x) { return (this.l.eval(x) * this.r.eval(x)) & 0x3fffffff }
}

function oo_dynamic_ast_kernel(n) {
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
    local root = nodes[nodes.len() - 1]
    local total = 0
    for (local i = 0; i < n; i++) {
        local x = (i & 31) - 8
        total = (total + root.eval(x)) & 0x3fffffff
    }
    return total
}
