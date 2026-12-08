class OoFieldSolver {
  constructor(alpha) {
    this.data = new Array(16);
    for (let i = 0; i < 16; i++) this.data[i] = (i - 7) * 0.25;
    this.alpha = alpha;
    this.bias = 0.0625;
  }
  advance(inject) {
    let acc = 0.0;
    let prev = this.data[15];
    for (let k = 0; k < 16; k++) {
      const cur = this.data[k];
      const next = this.data[(k + 1) & 15];
      let v = cur + this.alpha * (prev + next - 2.0 * cur) + this.bias;
      v = v * 0.9375;
      this.data[k] = v;
      prev = cur;
      acc = acc + v;
    }
    this.data[0] = this.data[0] + inject;
    return acc;
  }
}

function oo_method_loop_kernel(n) {
  const solver = new OoFieldSolver(0.125);
  let total = 0.0;
  for (let i = 0; i < n; i++) {
    const inj = ((i & 7) - 3) * 0.0625;
    total = total + solver.advance(inj) * 0.001;
  }
  return total;
}
