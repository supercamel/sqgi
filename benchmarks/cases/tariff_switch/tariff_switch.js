class UsageFlatTariff {
  price(units) { return units * 0.25; }
}
class UsageTierTariff {
  price(units) { return units > 4 ? 1 + (units - 4) * 0.125 : units * 0.25; }
}
class UsageMeter {
  constructor() { this.tariff = null; this.discount = null; this.usage = 0; this.cost = 0; }
  chargeUsage(units) {
    this.usage += units;
    let fee = this.tariff.price(units);
    if (this.discount !== null) fee *= 1 - this.discount;
    this.cost += fee;
    return fee;
  }
}

function tariff_switch_kernel(n) {
  const meter = new UsageMeter();
  const flat = new UsageFlatTariff(), tier = new UsageTierTariff();
  let total = 0;
  for (let i = 0; i < n; ++i) {
    if ((i & 63) === 0) meter.tariff = (i & 64) ? tier : flat;
    if ((i & 127) === 0) meter.discount = (i & 128) ? 0.125 : null;
    total += meter.chargeUsage((i * 11 & 63) / 8) * ((i & 3) + 1);
  }
  return total + meter.usage + meter.cost;
}
