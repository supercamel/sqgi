#pragma once

namespace hot_pages_workload {
struct Page {
    Int count;
    Int touch(Int i) {
        count = (count + i) & 65535;
        return count;
    }
};

struct Cache {
    Page pages[3] = {{7}, {13}, {29}};
    Page *front = &pages[0], *middle = &pages[1], *back = &pages[2], *bookmark = middle;

    Int hit(Int i) {
        Int key = (i ^ (i >> 3)) & 7;
        if (key >= 4) {
            Page *page = back;
            back = middle;
            middle = front;
            front = page;
        } else if (key >= 2) {
            Page *page = middle;
            middle = front;
            front = page;
        }
        Int value = front->touch(key + 1);
        if (key == 0) bookmark = back;
        return value + bookmark->count;
    }
};

inline Int visit_pages(Cache &cache, Int n) {
    Int score = 0;
    for (Int i = 0; i < n; ++i)
        score = (score + cache.hit(i)) & 0x3fffffff;
    return score;
}
}

BENCH_NOINLINE Int hot_pages(Int n) {
    using namespace hot_pages_workload;
    Cache cache;
    Int score = visit_pages(cache, n);
    return score + cache.front->count + 3 * cache.middle->count + 5 * cache.back->count + 7 * cache.bookmark->count;
}
