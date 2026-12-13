class PriceQuote {
  constructor(b, a) { this.bid = b; this.ask = a; }
  merge(other) {
    const b = this.bid > other.bid ? this.bid : other.bid;
    const a = this.ask < other.ask ? this.ask : other.ask;
    return new PriceQuote(b, a);
  }
}
function quote_spread_kernel(n) {
  let sum = 0.0;
  for (let i = 0; i < n; ++i) {
    const x = ((i * 13) & 63) * 0.03125;
    const y = ((i * 47) & 127) * 0.015625;
    const first = new PriceQuote(x, x + 0.5);
    const second = new PriceQuote(y, y + 0.25);
    const best = first.merge(second);
    sum += best.ask - best.bid;
  }
  return sum;
}
