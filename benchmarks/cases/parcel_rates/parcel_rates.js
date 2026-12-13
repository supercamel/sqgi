class ParcelTariff {
  constructor() { this.light = 17; this.standard = 73; }
  fee(weight) {
    if (weight <= this.light) return 3;
    if (weight <= this.standard) return 8;
    return 19;
  }
}

class ParcelAccount {
  constructor(prices) { this.tariff = prices; this.balance = 0; }
  charge(weight) { this.balance = (this.balance + this.tariff.fee(weight)) & 65535; }
}

function scanParcels(account, n) {
  let sum = 0;
  for (let i = 0; i < n; ++i) {
    account.charge((i * 37) & 127);
    sum = (sum + account.balance) & 0x3fffffff;
  }
  return sum;
}

function parcel_rates_kernel(n) {
  const prices = new ParcelTariff();
  const account = new ParcelAccount(prices);
  const half = n >> 1;
  const first = scanParcels(account, half);
  prices.light = 32;
  prices.standard = 65;
  return (first + scanParcels(account, n - half)) & 0x3fffffff;
}
