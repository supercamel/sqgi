// Two bins share one record. A transfer may debit and credit the same row.
function transfer_units(bins, n) {
    local total = 0
    for (local i = 0; i < n; ++i) {
        local a = bins[i & 15], b = bins[(i >> 2) & 15]
        local units = (a.stock >> 3) & 7
        a.stock -= units
        b.stock += units
        total = (total + a.stock * 7 + b.stock) & 0x3fffffff
    }
    return total
}

function bin_transfer_kernel(n) {
    local bins = []
    for (local k = 0; k < 16; ++k) bins.append({ stock = k * 13 + 41 })
    bins[13] = bins[2]
    local score = transfer_units(bins, n)
    foreach (k, b in bins) score += (k + 1) * b.stock
    return score
}
