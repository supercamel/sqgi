#pragma once

Int scalar_step(Int acc, Int a, Int b) { return (acc*33+a*17-b*9+97)%1000003; }
BENCH_NOINLINE Int direct_call(Int n) {
    Int acc=7; for(Int i=0;i<n;++i) acc=scalar_step(acc,i%251,i%127); return acc;
}
