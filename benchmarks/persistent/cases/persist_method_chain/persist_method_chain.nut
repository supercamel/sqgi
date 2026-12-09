class PersistAccount {
    balance = 0
    fee = 1
    tx = 0
    constructor(bal, fee) { this.balance = bal; this.fee = fee; this.tx = 0 }
    function compute_fee(amt) { return this.fee + (amt >> 4) }
    function debit(amt) {
        local f = this.compute_fee(amt)
        this.balance = (this.balance - amt - f) & 0x3fffffff
        this.tx = this.tx + 1
        return f
    }
    function credit(amt) {
        this.balance = (this.balance + amt) & 0x3fffffff
        this.tx = this.tx + 1
        return this.balance
    }
}

class PersistLedger {
    accounts = null
    fees = 0
    constructor() {
        this.accounts = [
            PersistAccount(10000, 1),
            PersistAccount(15000, 2),
            PersistAccount(20000, 1),
            PersistAccount(25000, 3)
        ]
        this.fees = 0
    }
    function transfer(from_idx, to_idx, amt) {
        local src = this.accounts[from_idx]
        local dst = this.accounts[to_idx]
        local f = src.debit(amt)
        this.fees = (this.fees + f) & 0x3fffffff
        return (dst.credit(amt) + this.fees) & 0x3fffffff
    }
}

function persist_method_chain_setup() { return PersistLedger() }
function persist_method_chain_step(ledger, i) {
    local a = i & 3
    local b = (i + 1) & 3
    return ledger.transfer(a, b, ((i * 7 + 5) & 63) + 1)
}
