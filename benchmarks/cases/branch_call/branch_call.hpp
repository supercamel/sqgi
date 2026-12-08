#pragma once

Int scalar_branch_step(Int acc, Int i) {
    Int delta=i%2==0?i%17:-(i%13); return (acc+delta+97)%1000003;
}
BENCH_NOINLINE Int branch_call(Int n) {
    Int acc=7; for(Int i=0;i<n;++i) acc=scalar_branch_step(acc,i); return acc;
}
