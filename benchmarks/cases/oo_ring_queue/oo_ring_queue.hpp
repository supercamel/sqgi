#pragma once

namespace oo_ring_ns {
class RingQueue {
public:
    std::vector<Int> buf;
    Int cap, mask, head, tail, count;
    explicit RingQueue(Int c) : buf(static_cast<size_t>(c), 0), cap(c), mask(c - 1), head(0), tail(0), count(0) {}
    bool is_empty() const { return count == 0; }
    bool is_full() const { return count == cap; }
    Int size() const { return count; }
    bool push(Int v) {
        if (count == cap) return false;
        buf[static_cast<size_t>(tail)] = v;
        tail = (tail + 1) & mask;
        count = count + 1;
        return true;
    }
    Int peek() const {
        if (count == 0) return -1;
        return buf[static_cast<size_t>(head)];
    }
    Int pop() {
        if (count == 0) return -1;
        Int v = buf[static_cast<size_t>(head)];
        head = (head + 1) & mask;
        count = count - 1;
        return v;
    }
};
} // namespace oo_ring_ns

BENCH_NOINLINE Int oo_ring_queue(Int n) {
    oo_ring_ns::RingQueue qa(16);
    oo_ring_ns::RingQueue qb(16);
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        for (Int k = 0; k < 4; ++k) {
            qa.push((i * 13 + k * 7) & 4095);
        }
        while (!qa.is_empty() && !qb.is_full()) {
            Int v = qa.pop();
            qb.push((v * 3 + 5) & 4095);
        }
        for (Int k = 0; k < 3; ++k) {
            if (!qb.is_empty()) {
                total = (total + qb.peek() + qb.pop()) & 0x3fffffff;
            }
        }
        total = (total + qa.size() + qb.size()) & 0x3fffffff;
    }
    return total;
}
