class AddRelay {
  constructor() { this.state = 11; }
  send(x) {
    this.state = (this.state + x + 17) & 4095;
    return this.state;
  }
}
class FoldRelay {
  constructor() { this.state = 5; }
  send(x) {
    this.state = ((this.state * 13) ^ x) & 4095;
    return this.state;
  }
}
class RelayChain {
  constructor(a, b) { this.first = a; this.second = b; }
  forward(x) { return this.second.send(this.first.send(x)); }
}
function relay_chain_kernel(n) {
  const a = new AddRelay(), b = new FoldRelay();
  const paths = [new RelayChain(a, b), new RelayChain(b, a), new RelayChain(a, a), new RelayChain(b, b)];
  let sum = 0;
  for (let i = 0; i < n; ++i) {
    const path = paths[((i * 7) ^ (i >> 4)) & 3];
    sum += path.forward((i * 19 + 3) & 1023);
  }
  return sum + a.state * 7 + b.state * 11;
}
