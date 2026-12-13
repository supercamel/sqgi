// The same two stateful relays can run in either order or both stages.
class AddRelay {
    state = 11
    function send(x) {
        this.state = (this.state + x + 17) & 4095
        return this.state
    }
}
class FoldRelay {
    state = 5
    function send(x) {
        this.state = ((this.state * 13) ^ x) & 4095
        return this.state
    }
}
class RelayChain {
    first = null
    second = null
    constructor(a, b) { this.first = a; this.second = b }
    function forward(x) { return this.second.send(this.first.send(x)) }
}

function relay_chain_kernel(n) {
    local a = AddRelay(), b = FoldRelay()
    local paths = [RelayChain(a, b), RelayChain(b, a), RelayChain(a, a), RelayChain(b, b)]
    local sum = 0
    for (local i = 0; i < n; ++i) {
        local path = paths[((i * 7) ^ (i >> 4)) & 3]
        sum += path.forward((i * 19 + 3) & 1023)
    }
    return sum + a.state * 7 + b.state * 11
}
