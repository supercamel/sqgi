// Each transfer reads both balances after updating them in order.
// Two positions name the same till, and some transfers return to their source.
class Till {
    cash = 0
    constructor(k) { this.cash = k * 11 + 50 }
    function post(amount) { this.cash = this.cash + amount }
}
function settle_tills(tills, n) {
    local total = 0
    for (local i = 0; i < n; ++i) {
        local a = tills[(i * 5) & 15], b = tills[(i >> 3) & 15]
        local amount = (i & 7) + 1
        a.post(-amount)
        b.post(amount)
        total = (total + a.cash * 3 + b.cash) & 0x3fffffff
    }
    return total
}
function till_pairs_kernel(n) {
    local tills = []
    for (local k = 0; k < 16; ++k) tills.append(Till(k))
    tills[9] = tills[3]
    local total = settle_tills(tills, n)
    foreach (k, till in tills) total += (k + 1) * till.cash
    return total
}
