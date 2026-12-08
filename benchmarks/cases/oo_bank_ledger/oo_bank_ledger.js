class OoAccount {
  constructor(id, balance, fee_num) {
    this.id = id;
    this.balance = balance;
    this.fee_num = fee_num;
    this.tx_count = 0;
  }
  deposit(amt) {
    if (amt <= 0) return 0;
    this.balance = this.balance + amt;
    this.tx_count = this.tx_count + 1;
    return amt;
  }
  withdraw(amt) {
    const fee = (amt * this.fee_num) >> 8;
    const need = amt + fee;
    if (amt <= 0 || this.balance < need) return -1;
    this.balance = this.balance - need;
    this.tx_count = this.tx_count + 1;
    return fee;
  }
  transfer_to(other, amt) {
    const fee = this.withdraw(amt);
    if (fee < 0) return -1;
    other.deposit(amt);
    return fee;
  }
}

class OoLedger {
  constructor() {
    this.accounts = [
      new OoAccount(0, 10000, 3),
      new OoAccount(1, 12000, 4),
      new OoAccount(2, 8000, 2),
      new OoAccount(3, 15000, 5),
      new OoAccount(4, 9000, 3),
      new OoAccount(5, 11000, 4),
      new OoAccount(6, 7000, 2),
      new OoAccount(7, 13000, 5),
    ];
    this.fees_collected = 0;
    this.rejected = 0;
  }
  process_tx(src_idx, dst_idx, amt) {
    if (src_idx === dst_idx) dst_idx = (dst_idx + 1) & 7;
    const src = this.accounts[src_idx];
    const dst = this.accounts[dst_idx];
    const fee = src.transfer_to(dst, amt);
    if (fee < 0) {
      this.rejected = this.rejected + 1;
      src.deposit(512);
      return 0;
    }
    this.fees_collected = this.fees_collected + fee;
    return fee;
  }
  audit_total() {
    let sum = this.fees_collected + this.rejected * 17;
    for (let i = 0; i < 8; i++) {
      const a = this.accounts[i];
      sum = sum + a.balance + a.tx_count * 3;
    }
    return sum;
  }
}

function oo_bank_ledger_kernel(n) {
  const ledger = new OoLedger();
  let total = 0;
  for (let i = 0; i < n; i++) {
    const src = (i * 5 + 1) & 7;
    const dst = (i * 3 + 2) & 7;
    const amt = ((i * 37 + 19) & 1023) + 64;
    const f = ledger.process_tx(src, dst, amt);
    total = (total + f) & 0x3fffffff;
  }
  return (total + ledger.audit_total()) & 0x3fffffff;
}
