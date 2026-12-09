class PersistAccount {
  constructor(bal, fee) { this.balance = bal; this.fee = fee; this.tx = 0; }
  compute_fee(amt) { return this.fee + (amt >> 4); }
  debit(amt) {
    const f = this.compute_fee(amt);
    this.balance = (this.balance - amt - f) & 0x3fffffff;
    this.tx = this.tx + 1;
    return f;
  }
  credit(amt) {
    this.balance = (this.balance + amt) & 0x3fffffff;
    this.tx = this.tx + 1;
    return this.balance;
  }
}

class PersistLedger {
  constructor() {
    this.accounts = [
      new PersistAccount(10000, 1),
      new PersistAccount(15000, 2),
      new PersistAccount(20000, 1),
      new PersistAccount(25000, 3)
    ];
    this.fees = 0;
  }
  transfer(from_idx, to_idx, amt) {
    const src = this.accounts[from_idx];
    const dst = this.accounts[to_idx];
    const f = src.debit(amt);
    this.fees = (this.fees + f) & 0x3fffffff;
    return (dst.credit(amt) + this.fees) & 0x3fffffff;
  }
}

function persist_method_chain_setup() { return new PersistLedger(); }
function persist_method_chain_step(ledger, i) {
  const a = i & 3;
  const b = (i + 1) & 3;
  return ledger.transfer(a, b, ((i * 7 + 5) & 63) + 1);
}
globalThis.persist_method_chain_setup = persist_method_chain_setup;
globalThis.persist_method_chain_step = persist_method_chain_step;
