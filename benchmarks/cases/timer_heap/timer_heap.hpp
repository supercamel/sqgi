#pragma once

BENCH_NOINLINE Int timer_heap(Int n) {
    std::vector<Int> heap;
    for (Int j = 0; j < 128; ++j) heap.push_back(j);
    Int sum = 0;
    for (Int i = 0; i < n; ++i) {
        Int first = heap[0], id = first & 127;
        Int due = first + (1 + ((id * 11 + i) & 63)) * 128;
        Int p = 0;
        while (2 * p + 1 < 128) {
            Int child = 2 * p + 1;
            if (child + 1 < 128 && heap[child+1] < heap[child]) ++child;
            if (due <= heap[child]) break;
            heap[p] = heap[child];
            p = child;
        }
        heap[p] = due;
        sum = (sum + first) & 0x3fffffff;
    }
    return sum;
}
