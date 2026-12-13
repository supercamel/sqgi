// Count the unit bins touched by a sequence of signed intervals.
function interval_bins_kernel(n) {
    local total = 0.0
    for (local i = 0; i < n; ++i) {
        local center = ((i * 67 & 2047) - 1024) * 0.03125
        local radius = sqrt(fabs(center) + 0.5)
        local lo = floor(center - radius)
        local hi = ceil(center + radius)
        total += (hi - lo) + lo * 0.125
    }
    return total
}
