class OoLruNode {
    key = 0
    val = 0
    prev = null
    next = null
    constructor(k, v) {
        this.key = k
        this.val = v
        this.prev = null
        this.next = null
    }
}

class OoLruCache {
    cap = 0
    count = 0
    head = null
    tail = null
    map = null
    constructor(cap) {
        this.cap = cap
        this.count = 0
        this.head = null
        this.tail = null
        this.map = {}
    }
    function unlink(node) {
        if (node.prev != null) node.prev.next = node.next
        else this.head = node.next
        if (node.next != null) node.next.prev = node.prev
        else this.tail = node.prev
        node.prev = null
        node.next = null
    }
    function push_front(node) {
        node.prev = null
        node.next = this.head
        if (this.head != null) this.head.prev = node
        else this.tail = node
        this.head = node
    }
    function get(k) {
        if (!(k in this.map)) return -1
        local node = this.map[k]
        if (node != this.head) {
            this.unlink(node)
            this.push_front(node)
        }
        return node.val
    }
    function put(k, v) {
        if (k in this.map) {
            local node = this.map[k]
            node.val = v
            if (node != this.head) {
                this.unlink(node)
                this.push_front(node)
            }
            return
        }
        if (this.count == this.cap) {
            local victim = this.tail
            this.unlink(victim)
            delete this.map[victim.key]
            this.count = this.count - 1
        }
        local node = OoLruNode(k, v)
        this.push_front(node)
        this.map[k] <- node
        this.count = this.count + 1
    }
}

function oo_lru_cache_kernel(n) {
    local cache = OoLruCache(8)
    local total = 0
    for (local i = 0; i < n; i++) {
        local k = (i * 5 + (i >> 3)) & 15
        local v = cache.get(k)
        if (v < 0) {
            local nv = (i * 13 + 7) & 1023
            cache.put(k, nv)
            total = (total + nv) & 0x3fffffff
        } else {
            total = (total + v * 3) & 0x3fffffff
        }
    }
    return total
}
