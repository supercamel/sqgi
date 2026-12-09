class OoAccount {
    id = 0
    balance = 0
    fee_num = 0
    tx_count = 0
    constructor(id, balance, fee_num) {
        this.id = id
        this.balance = balance
        this.fee_num = fee_num
        this.tx_count = 0
    }
    function deposit(amt) {
        if (amt <= 0) return 0
        this.balance = this.balance + amt
        this.tx_count = this.tx_count + 1
        return amt
    }
    function withdraw(amt) {
        local fee = (amt * this.fee_num) >> 8
        local need = amt + fee
        if (amt <= 0 || this.balance < need) return -1
        this.balance = this.balance - need
        this.tx_count = this.tx_count + 1
        return fee
    }
    function transfer_to(other, amt) {
        local fee = this.withdraw(amt)
        if (fee < 0) return -1
        other.deposit(amt)
        return fee
    }
}

class OoLedger {
    accounts = null
    fees_collected = 0
    rejected = 0
    constructor() {
        this.accounts = [
            OoAccount(0, 10000, 3),
            OoAccount(1, 12000, 4),
            OoAccount(2, 8000, 2),
            OoAccount(3, 15000, 5),
            OoAccount(4, 9000, 3),
            OoAccount(5, 11000, 4),
            OoAccount(6, 7000, 2),
            OoAccount(7, 13000, 5)
        ]
        this.fees_collected = 0
        this.rejected = 0
    }
    function process_tx(src_idx, dst_idx, amt) {
        if (src_idx == dst_idx) dst_idx = (dst_idx + 1) & 7
        local src = this.accounts[src_idx]
        local dst = this.accounts[dst_idx]
        local fee = src.transfer_to(dst, amt)
        if (fee < 0) {
            this.rejected = this.rejected + 1
            src.deposit(512)
            return 0
        }
        this.fees_collected = this.fees_collected + fee
        return fee
    }
    function audit_total() {
        local sum = this.fees_collected + this.rejected * 17
        for (local i = 0; i < 8; i++) {
            local a = this.accounts[i]
            sum = sum + a.balance + a.tx_count * 3
        }
        return sum
    }
}

function oo_bank_ledger_kernel(n) {
    local ledger = OoLedger()
    local total = 0
    for (local i = 0; i < n; i++) {
        local src = (i * 5 + 1) & 7
        local dst = (i * 3 + 2) & 7
        local amt = ((i * 37 + 19) & 1023) + 64
        local f = ledger.process_tx(src, dst, amt)
        total = (total + f) & 0x3fffffff
    }
    return (total + ledger.audit_total()) & 0x3fffffff
}
