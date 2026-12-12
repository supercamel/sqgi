class PlainWrap {
  packed(mass) { return mass + 0.125; }
}
class PaddedWrap {
  packed(mass) { return mass * 1.125 + 0.25; }
}
class ParcelBatch {
  constructor(w, n) { this.weight = w; this.count = n; }
  score() { return this.weight + this.count * 0.5; }
}
class PackingLine {
  constructor() {
    this.wrap = null;
    this.last = new ParcelBatch(0, 0);
    this.weight = 0;
    this.count = 0;
  }
  packBatch(mass) {
    this.count += 1;
    this.weight += this.wrap.packed(mass);
    const batch = new ParcelBatch(this.weight, this.count);
    if (batch.weight >= 16) {
      this.last = batch;
      this.weight = 0;
      this.count = 0;
    }
    return batch.score() + this.last.score() * 0.125;
  }
}

function parcel_batches_kernel(n) {
  const line = new PackingLine(), plain = new PlainWrap(), padded = new PaddedWrap();
  let total = 0;
  for (let i = 0; i < n; ++i) {
    if ((i & 63) === 0) line.wrap = (i & 64) ? padded : plain;
    total += line.packBatch(0.25 + (i * 17 & 63) / 16);
  }
  return total + line.weight + line.count;
}
