#pragma once

BENCH_NOINLINE Int numeric_loop(Int n) {
    Int acc=13;
    for(Int i=0;i<n;++i) acc=(acc+(i%997)*31+(acc%17)*7+11)%1000000007;
    return acc;
}
