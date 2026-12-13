#pragma once

BENCH_NOINLINE Int packet_queue(Int n) {
    struct Packet { Int value, extra; bool has_extra; };
    Packet queue[16] = {};
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        const Int slot = i & 15;
        const Packet old = queue[slot];
        Packet packet{(i * 37 + total) & 1023, 0, false};
        if ((packet.value & 3) == 1) {
            packet.extra = i & 31;
            packet.has_extra = true;
        }
        queue[slot] = packet;
        const Int delta = old.has_extra ? old.extra : 0;
        total = (total + old.value + delta) & 0x3fffffff;
    }
    return total + queue[0].value;
}
