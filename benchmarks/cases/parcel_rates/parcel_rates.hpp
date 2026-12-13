#pragma once

namespace parcel_rates_workload {
struct Tariff {
    Int light, standard;
    Int fee(Int weight) const {
        if (weight <= light) return 3;
        if (weight <= standard) return 8;
        return 19;
    }
};

struct Account {
    Tariff &tariff;
    Int balance;
    void charge(Int weight) { balance = (balance + tariff.fee(weight)) & 65535; }
};

inline Int scan(Account &account, Int n) {
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        account.charge((i * 37) & 127);
        total = (total + account.balance) & 0x3fffffff;
    }
    return total;
}
}

BENCH_NOINLINE Int parcel_rates(Int n) {
    using namespace parcel_rates_workload;
    Tariff prices{17, 73};
    Account account{prices, 0};
    Int half = n >> 1;
    Int first = scan(account, half);
    prices.light = 32;
    prices.standard = 65;
    return (first + scan(account, n - half)) & 0x3fffffff;
}
