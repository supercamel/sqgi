class OoRingQueue {
    buf = null
    mask = 0
    cap = 0
    head = 0
    tail = 0
    count = 0
    constructor(cap) {
        this.buf = array(cap, 0)
        this.cap = cap
        this.mask = cap - 1
        this.head = 0
        this.tail = 0
        this.count = 0
    }
    function is_empty() { return this.count == 0 }
    function is_full() { return this.count == this.cap }
    function size() { return this.count }
    function push(v) {
        if (this.count == this.cap) return false
        this.buf[this.tail] = v
        this.tail = (this.tail + 1) & this.mask
        this.count = this.count + 1
        return true
    }
    function peek() {
        if (this.count == 0) return -1
        return this.buf[this.head]
    }
    function pop() {
        if (this.count == 0) return -1
        local v = this.buf[this.head]
        this.head = (this.head + 1) & this.mask
        this.count = this.count - 1
        return v
    }
}

function oo_ring_queue_kernel(n) {
    local qa = OoRingQueue(16)
    local qb = OoRingQueue(16)
    local total = 0
    for (local i = 0; i < n; i++) {
        for (local k = 0; k < 4; k++) {
            qa.push((i * 13 + k * 7) & 4095)
        }
        while (!qa.is_empty() && !qb.is_full()) {
            local v = qa.pop()
            qb.push((v * 3 + 5) & 4095)
        }
        for (local k = 0; k < 3; k++) {
            if (!qb.is_empty()) {
                total = (total + qb.peek() + qb.pop()) & 0x3fffffff
            }
        }
        total = (total + qa.size() + qb.size()) & 0x3fffffff
    }
    return total
}
