class PersistAccount:
    __slots__ = ("balance", "fee", "tx")
    def __init__(self, bal, fee):
        self.balance = bal; self.fee = fee; self.tx = 0
    def compute_fee(self, amt): return self.fee + (amt >> 4)
    def debit(self, amt):
        f = self.compute_fee(amt)
        self.balance = (self.balance - amt - f) & 0x3fffffff
        self.tx += 1
        return f
    def credit(self, amt):
        self.balance = (self.balance + amt) & 0x3fffffff
        self.tx += 1
        return self.balance

class PersistLedger:
    __slots__ = ("accounts", "fees")
    def __init__(self):
        self.accounts = [
            PersistAccount(10000, 1),
            PersistAccount(15000, 2),
            PersistAccount(20000, 1),
            PersistAccount(25000, 3),
        ]
        self.fees = 0
    def transfer(self, from_idx, to_idx, amt):
        src = self.accounts[from_idx]
        dst = self.accounts[to_idx]
        f = src.debit(amt)
        self.fees = (self.fees + f) & 0x3fffffff
        return (dst.credit(amt) + self.fees) & 0x3fffffff

def persist_method_chain_setup(): return PersistLedger()
def persist_method_chain_step(ledger, i):
    return ledger.transfer(i & 3, (i + 1) & 3, ((i * 7 + 5) & 63) + 1)
