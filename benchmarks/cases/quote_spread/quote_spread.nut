// The best bid and ask may come from different quotes. Only the spread
// survives the iteration, even when one input supplies both prices.
class PriceQuote {
    bid = 0.0
    ask = 0.0
    constructor(b, a) { this.bid = b; this.ask = a }
    function merge(other) {
        local b = this.bid > other.bid ? this.bid : other.bid
        local a = this.ask < other.ask ? this.ask : other.ask
        return PriceQuote(b, a)
    }
}
function quote_spread_kernel(n) {
    local sum = 0.0
    for (local i = 0; i < n; ++i) {
        local x = ((i * 13) & 63) * 0.03125
        local y = ((i * 47) & 127) * 0.015625
        local first = PriceQuote(x, x + 0.5)
        local second = PriceQuote(y, y + 0.25)
        local best = first.merge(second)
        sum += best.ask - best.bid
    }
    return sum
}
