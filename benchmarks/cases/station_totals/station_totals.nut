function station_totals_kernel(n) {
    local stations = {}
    for (local i = 0; i < n; ++i) {
        local id = (i * 29) % 113
        if (!(id in stations)) stations[id] <- [0, 0]
        local row = stations[id]
        row[0] += 1
        row[1] += (i * 17) % 61 - 30
    }
    local total = 0
    for (local id = 0; id < 113; ++id) {
        if (id in stations) {
            local row = stations[id]
            total += (id + 1) * (31 * row[0] + row[1])
        }
    }
    return total
}
