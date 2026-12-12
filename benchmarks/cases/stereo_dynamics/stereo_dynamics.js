class StereoPair {
  constructor(l, r) { this.left = l; this.right = r; }
  add(b) { return new StereoPair(this.left + b.left, this.right + b.right); }
  scale(g) { return new StereoPair(this.left * g, this.right * g); }
  power() { return (this.left * this.left + this.right * this.right) * 0.5; }
}
class StereoCompressor {
  constructor() { this.envelope = 0; }
  compress(pair, blend = 0.75) {
    const level = Math.sqrt(pair.power());
    this.envelope += (level - this.envelope) * (level > this.envelope ? 0.25 : 0.03125);
    const wet = pair.scale(1 / (1 + this.envelope));
    return wet.scale(blend).add(pair.scale(1 - blend));
  }
  renderStereo(l, r) {
    const output = this.compress(new StereoPair(l, r));
    return output.left + output.right * 0.5 + this.envelope;
  }
}

function stereo_dynamics_kernel(n) {
  const effect = new StereoCompressor();
  let total = 0;
  for (let i = 0; i < n; ++i) {
    const l = ((i * 13 & 127) - 64) / 64;
    const r = ((i * 29 & 255) - 128) / 128;
    total += effect.renderStereo(l, r);
  }
  return total;
}
