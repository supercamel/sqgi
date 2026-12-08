class OoBstNode {
    key = 0
    val = 0
    left = null
    right = null
    constructor(k, v) {
        this.key = k
        this.val = v
        this.left = null
        this.right = null
    }
    function insert(k, v) {
        if (k < this.key) {
            if (this.left == null) this.left = OoBstNode(k, v)
            else this.left.insert(k, v)
        } else if (k > this.key) {
            if (this.right == null) this.right = OoBstNode(k, v)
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

function oo_bst_dynamic_kernel(n) {
    local root = OoBstNode(31, 1)
    for (local i = 0; i < 31; i++) {
        local k = (i * 19 + 7) & 63
        root.insert(k, i + 1)
    }
    local total = 0
    for (local i = 0; i < n; i++) {
        local q = (i * 11 + 3) & 63
        local v = root.find(q)
        if (v >= 0) total = (total + v) & 0x3fffffff
        if ((i & 7) == 0) {
            local uk = ((i >> 3) * 19 + 7) & 63
            total = (total + root.add_val(uk, 3)) & 0x3fffffff
        }
    }
    return total
}
