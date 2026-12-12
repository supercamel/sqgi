// Only a completed batch keeps its record. Wrapping policy changes mid-batch.
class PlainWrap {
    function packed(mass) { return mass + 0.125 }
}
class PaddedWrap {
    function packed(mass) { return mass * 1.125 + 0.25 }
}
class ParcelBatch {
    weight = 0.0
    count = 0.0
    constructor(w, n) { this.weight = w; this.count = n }
    function score() { return this.weight + this.count * 0.5 }
}
class PackingLine {
    wrap = null
    last = null
    weight = 0.0
    count = 0.0
    constructor() { this.last = ParcelBatch(0.0, 0.0) }
    function packBatch(mass) {
        this.count += 1.0
        this.weight += this.wrap.packed(mass)
        local batch = ParcelBatch(this.weight, this.count)
        if (batch.weight >= 16.0) {
            this.last = batch
            this.weight = 0.0
            this.count = 0.0
        }
        return batch.score() + this.last.score() * 0.125
    }
}

function parcel_batches_kernel(n) {
    local line = PackingLine(), plain = PlainWrap(), padded = PaddedWrap()
    local total = 0.0
    for (local i = 0; i < n; ++i) {
        if ((i & 63) == 0) line.wrap = (i & 64) ? padded : plain
        total += line.packBatch(0.25 + (i * 17 & 63) / 16.0)
    }
    return total + line.weight + line.count
}
