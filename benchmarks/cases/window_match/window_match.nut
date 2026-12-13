function window_match_kernel(n) {
    // A half-open time window can cross the end of the clock cycle.
    local start = 209, total = 0
    for (local i = 0; i < n; ++i) {
        local tick = ((i * 71 + 17) ^ (i >> 5)) & 255
        local stop = (start + 45) & 255
        local inside = (tick >= start && tick < stop) ||
                       (stop < start && (tick >= start || tick < stop))
        if (inside) total = (total + tick + 1) & 0x3fffffff
        start = (start + (inside ? 13 : 3)) & 255
    }
    return total + start
}
