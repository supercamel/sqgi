function rolling_tally_kernel(n) {
    local value = 13
    local credit = function(x) { value += x }
    local charge = function(x) {
        value = (value - x) & 65535
        return value
    }
    local total = 0
    for (local i = 0; i < n; ++i) {
        credit((i * 7) & 31)
        if (i & 4) credit(3)
        total += charge((i * 11) & 31)
    }
    return total + value
}
