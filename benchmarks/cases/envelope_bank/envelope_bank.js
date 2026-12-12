class Envelope {
  constructor() { this.level = 0.0; }
  sample(x) {
    if (x < 0.0) x = -x;
    const rate = x > this.level ? 0.5 : 0.0625;
    this.level += (x - this.level) * rate;
    return this.level;
  }
}

class EnvelopeBank {
  constructor() {
    this.channels = [];
    this.gains = [];
    for (let k = 0; k < 16; ++k) {
      this.channels.push(new Envelope());
      this.gains.push(0.25 + (k & 7) * 0.0625);
    }
  }
  frame(i) {
    let peak = 0.0;
    for (let j = 0; j < 3; ++j) {
      const k = (i + j * 5) & 15;
      const x = (((i * 97 + j * 29) & 1023) - 512) * 0.001953125;
      const y = this.channels[k].sample(x) * this.gains[k];
      if (y > peak) peak = y;
    }
    return peak;
  }
}

function monitorLevels(bank, n) {
  let total = 0.0;
  for (let i = 0; i < n; ++i) total += bank.frame(i);
  return total;
}

function envelope_bank_kernel(n) {
  const bank = new EnvelopeBank();
  let total = monitorLevels(bank, n);
  for (let k = 0; k < bank.channels.length; ++k) total += (k + 1) * bank.channels[k].level;
  return total;
}
