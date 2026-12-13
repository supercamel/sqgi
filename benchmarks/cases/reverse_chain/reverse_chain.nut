// Move one node per step and start a new pass at each end of the chain.
class ChainItem {
    id = 0
    next = null
    constructor(k, rest) { this.id = k; this.next = rest }
}

class ChainCursor {
    pending = null
    done = null
    constructor() {
        for (local k = 19; k > 0; --k) this.pending = ChainItem(k, this.pending)
    }
    function advance() {
        local item = this.pending
        this.pending = item.next
        item.next = this.done
        this.done = item
        if (this.pending == null) {
            this.pending = this.done
            this.done = null
        }
        return item.id
    }
}

function reverse_steps(cursor, n) {
    local score = 0
    for (local i = 0; i < n; ++i)
        score = (score + cursor.advance() * (1 + (i & 31))) & 0x3fffffff
    return score
}

function reverse_chain_kernel(n) {
    local cursor = ChainCursor()
    local score = reverse_steps(cursor, n)
    local item = cursor.pending
    for (local k = 1; k <= 19; ++k) {
        if (k == 20 - (n % 19)) {
            if (item != null) throw "pending length"
            item = cursor.done
        }
        score += item.id * k
        item = item.next
    }
    if (item != null) throw "chain length"
    return score
}
