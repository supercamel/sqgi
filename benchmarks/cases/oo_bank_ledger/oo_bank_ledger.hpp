#pragma once
#include <memory>

namespace oo_bank_ns {
class Account {
public:
    Int id, balance, fee_num, tx_count;
    Account(Int id_, Int bal_, Int fee_) : id(id_), balance(bal_), fee_num(fee_), tx_count(0) {}
    Int deposit(Int amt) {
        if (amt <= 0) return 0;
        balance = balance + amt;
        tx_count = tx_count + 1;
        return amt;
    }
    Int withdraw(Int amt) {
        Int fee = (amt * fee_num) >> 8;
        Int need = amt + fee;
        if (amt <= 0 || balance < need) return -1;
        balance = balance - need;
        tx_count = tx_count + 1;
        return fee;
    }
    Int transfer_to(Account &other, Int amt) {
        Int fee = withdraw(amt);
        if (fee < 0) return -1;
        other.deposit(amt);
        return fee;
    }
};

class Ledger {
public:
    std::vector<Account> accounts;
    Int fees_collected = 0;
    Int rejected = 0;
    Ledger() {
        accounts.reserve(8);
        accounts.emplace_back(0, 10000, 3);
        accounts.emplace_back(1, 12000, 4);
        accounts.emplace_back(2, 8000, 2);
        accounts.emplace_back(3, 15000, 5);
        accounts.emplace_back(4, 9000, 3);
        accounts.emplace_back(5, 11000, 4);
        accounts.emplace_back(6, 7000, 2);
        accounts.emplace_back(7, 13000, 5);
    }
    Int process_tx(Int src_idx, Int dst_idx, Int amt) {
        if (src_idx == dst_idx) dst_idx = (dst_idx + 1) & 7;
        Account &src = accounts[static_cast<size_t>(src_idx)];
        Account &dst = accounts[static_cast<size_t>(dst_idx)];
        Int fee = src.transfer_to(dst, amt);
        if (fee < 0) {
            rejected = rejected + 1;
            src.deposit(512);
            return 0;
        }
        fees_collected = fees_collected + fee;
        return fee;
    }
    Int audit_total() const {
        Int sum = fees_collected + rejected * 17;
        for (Int i = 0; i < 8; ++i) {
            const Account &a = accounts[static_cast<size_t>(i)];
            sum = sum + a.balance + a.tx_count * 3;
        }
        return sum;
    }
};
} // namespace oo_bank_ns

BENCH_NOINLINE Int oo_bank_ledger(Int n) {
    oo_bank_ns::Ledger ledger;
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        Int src = (i * 5 + 1) & 7;
        Int dst = (i * 3 + 2) & 7;
        Int amt = ((i * 37 + 19) & 1023) + 64;
        Int f = ledger.process_tx(src, dst, amt);
        total = (total + f) & 0x3fffffff;
    }
    return (total + ledger.audit_total()) & 0x3fffffff;
}
