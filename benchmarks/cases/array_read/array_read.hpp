#pragma once

BENCH_NOINLINE Int array_read(Int n) {
    const std::array<Int,4> a={{1,2,3,4}};Int sum=0;
    for(Int i=0;i<n;++i) sum+=a[i%4];
    return sum;
}
