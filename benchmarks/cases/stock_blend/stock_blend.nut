// Replenish a line before a sale if stock is low. Two catalogue entries
// refer to the same inventory, so the order of updates affects costs.
class StockLine {
    units = 0
    cost = 0.0
    constructor(k) {
        this.units = k + 9
        this.cost = 1.0 + 0.125 * k
    }
    function receive(count, price) {
        local value = this.cost * this.units + price * count
        this.units = this.units + count
        this.cost = value / this.units
    }
    function sell(count, price) {
        if (this.units < count) this.receive(count + 9, price)
        this.units = this.units - count
        return this.cost * count
    }
}

function value_sales(lines, n) {
    local total = 0.0
    for (local i = 0; i < n; ++i) {
        local k = (i * 7 + (i >> 3)) & 31
        local price = 0.5 + ((i * 13) & 63).tofloat() * 0.03125
        total += lines[k].sell(1 + ((i >> 2) & 7), price)
    }
    return total
}

function stock_blend_kernel(n) {
    local lines = []
    for (local k = 0; k < 32; ++k) lines.append(StockLine(k))
    lines[27] = lines[5]
    local total = value_sales(lines, n)
    foreach (k, line in lines) total += (k + 1) * line.units * line.cost
    return total
}
