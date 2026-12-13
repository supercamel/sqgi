#pragma once

namespace reverse_chain_workload {
struct Item {
    Int id;
    Item *next;
};

struct Cursor {
    std::array<Item, 19> items{};
    Item *pending = nullptr, *done = nullptr;

    Cursor() {
        for (Int k = 19; k > 0; --k) {
            items[k - 1] = {k, pending};
            pending = &items[k - 1];
        }
    }

    Int advance() {
        Item *item = pending;
        pending = item->next;
        item->next = done;
        done = item;
        if (!pending) {
            pending = done;
            done = nullptr;
        }
        return item->id;
    }
};

inline Int reverse_steps(Cursor &cursor, Int n) {
    Int score = 0;
    for (Int i = 0; i < n; ++i)
        score = (score + cursor.advance() * (1 + (i & 31))) & 0x3fffffff;
    return score;
}
}

BENCH_NOINLINE Int reverse_chain(Int n) {
    using namespace reverse_chain_workload;
    Cursor cursor;
    Int score = reverse_steps(cursor, n);
    Item *item = cursor.pending;
    for (Int k = 1; k <= 19; ++k) {
        if (k == 20 - (n % 19)) {
            if (item) return -1;
            item = cursor.done;
        }
        if (!item) return -1;
        score += item->id * k;
        item = item->next;
    }
    return item ? -1 : score;
}
