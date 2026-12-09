class OoAccount:
    def __init__(self, acc_id, balance, fee_num):
        self.id = acc_id
        self.balance = balance
        self.fee_num = fee_num
        self.tx_count = 0

    def deposit(self, amt):
        if amt <= 0:
            return 0
        self.balance = self.balance + amt
        self.tx_count = self.tx_count + 1
        return amt

    def withdraw(self, amt):
        fee = (amt * self.fee_num) >> 8
        need = amt + fee
        if amt <= 0 or self.balance < need:
            return -1
        self.balance = self.balance - need
        self.tx_count = self.tx_count + 1
        return fee

    def transfer_to(self, other, amt):
        fee = self.withdraw(amt)
        if fee < 0:
            return -1
        other.deposit(amt)
        return fee


class OoLedger:
    def __init__(self):
        self.accounts = [
            OoAccount(0, 10000, 3),
            OoAccount(1, 12000, 4),
            OoAccount(2, 8000, 2),
            OoAccount(3, 15000, 5),
            OoAccount(4, 9000, 3),
            OoAccount(5, 11000, 4),
            OoAccount(6, 7000, 2),
            OoAccount(7, 13000, 5),
        ]
        self.fees_collected = 0
        self.rejected = 0

    def process_tx(self, src_idx, dst_idx, amt):
        if src_idx == dst_idx:
            dst_idx = (dst_idx + 1) & 7
        src = self.accounts[src_idx]
        dst = self.accounts[dst_idx]
        fee = src.transfer_to(dst, amt)
        if fee < 0:
            self.rejected = self.rejected + 1
            src.deposit(512)
            return 0
        self.fees_collected = self.fees_collected + fee
        return fee

    def audit_total(self):
        total = self.fees_collected + self.rejected * 17
        for i in range(8):
            a = self.accounts[i]
            total = total + a.balance + a.tx_count * 3
        return total


def oo_bank_ledger_kernel(n):
    ledger = OoLedger()
    total = 0
    for i in range(n):
        src = (i * 5 + 1) & 7
        dst = (i * 3 + 2) & 7
        amt = ((i * 37 + 19) & 1023) + 64
        f = ledger.process_tx(src, dst, amt)
        total = (total + f) & 0x3fffffff
    return (total + ledger.audit_total()) & 0x3fffffff
