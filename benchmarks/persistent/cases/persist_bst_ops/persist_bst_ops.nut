class PersistBstNode {
    key = 0
    val = 0
    left = null
    right = null
    constructor(k, v) { this.key = k; this.val = v; this.left = null; this.right = null }
    function insert(k, v) {
        if (k < this.key) {
            if (this.left == null) this.left = PersistBstNode(k, v)
            else this.left.insert(k, v)
        } else if (k > this.key) {
            if (this.right == null) this.right = PersistBstNode(k, v)
            else this.right.insert(k, v)
        } else {
            this.val = v
        }
    }
    function find(k) {
        local cur = this
        while (cur != null) {
            if (k == cur.key) return cur.val
            cur = k < cur.key ? cur.left : cur.right
        }
        return -1
    }
    function add_val(k, delta) {
        local cur = this
        while (cur != null) {
            if (k == cur.key) {
                cur.val = (cur.val + delta) & 0x3fffffff
                return cur.val
            }
            cur = k < cur.key ? cur.left : cur.right
        }
        return 0
    }
}

function persist_bst_ops_setup() {
    local root = PersistBstNode(31, 1)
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
