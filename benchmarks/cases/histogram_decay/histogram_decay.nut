// A second index can refer to the bin just updated.
class DecayBin {
    level = 0
    function feed(amount) {
        this.level = (this.level * 15 + amount) >> 4
        return this.level
    }
    function decay() {
        this.level -= this.level >> 3
        return this.level
    }
}

function sample_bins(bins, i) {
    local after = bins[(i * 5) & 7].feed((i * 29) & 1023)
    return after - bins[(i >> 2) & 7].decay()
}

function accumulate_bins(bins, sample, n) {
    local score = 0
    for (local i = 0; i < n; ++i)
        score = (score + sample(bins, i)) & 0x3fffffff
    return score
}

function histogram_decay_kernel(n) {
    local bins = []
    for (local k = 0; k < 8; ++k) bins.append(DecayBin())
    local score = accumulate_bins(bins, sample_bins, n)
    foreach (b in bins) score += b.level
    return score
}
