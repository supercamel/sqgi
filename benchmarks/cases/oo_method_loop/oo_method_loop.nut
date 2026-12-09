class OoFieldSolver {
    data = null
    alpha = 0.125
    bias = 0.0
    constructor(alpha) {
        this.data = array(16, 0.0)
        for (local i = 0; i < 16; i++) this.data[i] = (i - 7).tofloat() * 0.25
        this.alpha = alpha
        this.bias = 0.0625
    }
    function advance(inject) {
        local acc = 0.0
        local prev = this.data[15]
        for (local k = 0; k < 16; k++) {
            local cur = this.data[k]
            local next = this.data[(k + 1) & 15]
            local v = cur + this.alpha * (prev + next - 2.0 * cur) + this.bias
            v = v * 0.9375
            this.data[k] = v
            prev = cur
            acc = acc + v
        }
        this.data[0] = this.data[0] + inject
        return acc
    }
}

function oo_method_loop_kernel(n) {
    local solver = OoFieldSolver(0.125)
    local total = 0.0
    for (local i = 0; i < n; i++) {
        local inj = ((i & 7) - 3).tofloat() * 0.0625
        total = total + solver.advance(inj) * 0.001
    }
    return total
}
