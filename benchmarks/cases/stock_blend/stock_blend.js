class StockLine {
  constructor(k) {
    this.units = k + 9;
    this.cost = 1.0 + 0.125 * k;
  }
  receive(count, price) {
    const value = this.cost * this.units + price * count;
    this.units += count;
    this.cost = value / this.units;
  }
  sell(count, price) {
    if (this.units < count) this.receive(count + 9, price);
    this.units -= count;
    return this.cost * count;
  }
}

function valueSales(lines, n) {
  let total = 0.0;
  for (let i = 0; i < n; ++i) {
    const k = (i * 7 + (i >> 3)) & 31;
    const price = 0.5 + ((i * 13) & 63) * 0.03125;
    total += lines[k].sell(1 + ((i >> 2) & 7), price);
  }
  return total;
}

function stock_blend_kernel(n) {
  const lines = [];
  for (let k = 0; k < 32; ++k) lines.push(new StockLine(k));
  lines[27] = lines[5];
  let total = valueSales(lines, n);
  for (let k = 0; k < lines.length; ++k) total += (k + 1) * lines[k].units * lines[k].cost;
  return total;
}
