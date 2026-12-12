// Two ordered updates can target the same node. A held position must stay unchanged.
class SpringVec {
    x = 0.0
    y = 0.0
    constructor(x, y) { this.x = x; this.y = y }
    function plus(v) { return SpringVec(this.x + v.x, this.y + v.y) }
    function minus(v) { return SpringVec(this.x - v.x, this.y - v.y) }
    function scale(k) { return SpringVec(this.x * k, this.y * k) }
    function norm2() { return this.x * this.x + this.y * this.y }
}

class SpringNode {
    pos = null
    vel = null
    constructor() { this.pos = SpringVec(0.0, 0.0); this.vel = SpringVec(0.0, 0.0) }
    function advance(force) {
        this.vel = this.vel.scale(0.875).plus(force).minus(this.pos.scale(0.03125))
        this.pos = this.pos.plus(this.vel)
        return this.vel.norm2() + this.pos.norm2() * 0.03125
    }
    function coupleNodes(other, x, y) {
        local pull = other.pos.minus(this.pos).scale(0.0625)
        local first = this.advance(pull.plus(SpringVec(x, y)))
        return first * 0.25 + other.advance(pull.scale(-1.0))
    }
}

function spring_ring_kernel(n) {
    local nodes = [SpringNode(), SpringNode(), SpringNode(), SpringNode()]
    local held = nodes[0].pos, total = 0.0
    for (local i = 0; i < n; ++i) {
        local a = nodes[i & 3], b = (i & 31) == 31 ? a : nodes[(i + 1) & 3]
        if ((i & 15) == 0) held = a.pos
        local x = ((i * 13 & 63) - 31) / 512.0, y = ((i * 29 & 127) - 63) / 1024.0
        total += a.coupleNodes(b, x, y) + held.norm2()
    }
    return total
}
