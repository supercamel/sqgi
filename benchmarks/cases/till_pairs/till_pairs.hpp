#pragma once

BENCH_NOINLINE Int till_pairs(Int n) {
    struct Till {
        Int cash;
        void post(Int amount) { cash += amount; }
    } storage[16];
    Till *tills[16];
    for (Int k = 0; k < 16; ++k) {
        storage[k].cash = k * 11 + 50;
        tills[k] = &storage[k];
    }
    tills[9] = tills[3];
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        Till &a = *tills[(i * 5) & 15], &b = *tills[(i >> 3) & 15];
        Int amount = (i & 7) + 1;
        a.post(-amount);
        b.post(amount);
        total = (total + a.cash * 3 + b.cash) & 0x3fffffff;
    }
    for (Int k = 0; k < 16; ++k) total += (k + 1) * tills[k]->cash;
    return total;
}
