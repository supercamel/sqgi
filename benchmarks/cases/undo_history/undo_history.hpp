#pragma once
#include <memory>
#include <utility>

BENCH_NOINLINE Int undo_history(Int n) {
    struct Edit {
        Int value;
        std::unique_ptr<Edit> prev;
        Edit(Int v, std::unique_ptr<Edit> p) : value(v), prev(std::move(p)) {}
    };
    std::unique_ptr<Edit> head;
    Int sum = 0;
    for (Int i = 0; i < n; ++i) {
        if ((i & 127) == 0) head.reset();
        if (head && (i & 7) >= 6) {
            auto prev = std::move(head->prev);
            head = std::move(prev);
        } else {
            Int old = head ? head->value : 0;
            head.reset(new Edit((old * 13 + i) & 65535, std::move(head)));
        }
        if (head) sum = (sum + head->value) & 0x3fffffff;
    }
    return sum;
}
