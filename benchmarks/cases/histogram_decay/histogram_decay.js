class DecayBin {
  constructor() { this.level = 0; }
  feed(amount) {
    this.level = (this.level * 15 + amount) >> 4;
    return this.level;
  }
  decay() {
    this.level -= this.level >> 3;
    return this.level;
  }
}

function sampleBins(bins, i) {
  const after = bins[(i * 5) & 7].feed((i * 29) & 1023);
  return after - bins[(i >> 2) & 7].decay();
}

function accumulateBins(bins, sample, n) {
  let score = 0;
  for (let i = 0; i < n; ++i)
    score = (score + sample(bins, i)) & 0x3fffffff;
  return score;
}

function histogram_decay_kernel(n) {
  const bins = [];
  for (let k = 0; k < 8; ++k) bins.push(new DecayBin());
  let score = accumulateBins(bins, sampleBins, n);
  for (const bin of bins) score += bin.level;
  return score;
}
