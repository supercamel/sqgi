class MixChannel {
  constructor(gain) { this.gain = gain; this.previous = 0.0; }
  sample(x) {
    const y = x * this.gain + this.previous * 0.25;
    this.previous = x;
    return y;
  }
}
class MixBus {
  constructor() {
    this.channels = [new MixChannel(0.5), new MixChannel(1.25), new MixChannel(0.75), new MixChannel(-0.25)];
  }
  mixPair(i, x) {
    const a = this.channels[i & 3].sample(x);
    const b = this.channels[(i >> 2) & 3].sample(x - 0.5);
    return a * 0.75 + b;
  }
}

function channel_mix_kernel(n) {
  const bus = new MixBus();
  let total = 0;
  for (let i = 0; i < n; ++i) total += bus.mixPair(i, ((i * 13) & 63) - 32);
  return total;
}
