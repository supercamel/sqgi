function counter_banks_kernel(n) {
    local left = { low = 5, mid = 11, high = 3, enabled = true }
    local right = { high = 7, mid = 19, low = 13, enabled = false }
    local active = left, other = right, total = 0
    for (local i = 0; i < n; ++i) {
        if ((i & 15) == 7) {
            local previous = active
            active = other
            other = previous
        }
        local sample = (i * 37 + total) & 255
        local key = sample < 40 ? "low" : (sample < 190 ? "mid" : "high")
        local delta = (sample & 7) + (active.enabled ? 2 : 1)
        local v = (active[key] += delta)
        total = (total + v * 5 + other[key]) & 65535
    }
    return total + left.mid * 3 + right.high * 7 + active.low
}
