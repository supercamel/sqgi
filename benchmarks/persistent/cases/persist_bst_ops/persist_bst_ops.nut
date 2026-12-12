function persist_bst_ops_setup() {
    local root = OoBstNode(31, 1)
    for (local i = 0; i < 31; i++) {
        local k = (i * 19 + 7) & 63
        root.insert(k, i + 1)
    }
    return root
}

function persist_bst_ops_step(root, i) {
    local q = (i * 11 + 3) & 63
    local v = root.find(q)
    local out = v >= 0 ? v : 0
    if ((i & 7) == 0) {
        local uk = ((i >> 3) * 19 + 7) & 63
        out = (out + root.add_val(uk, 3)) & 0x3fffffff
    }
    return out
}
