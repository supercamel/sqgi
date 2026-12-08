#pragma once

BENCH_NOINLINE double array_float(Int n) {
    const std::array<double,4> a={{0.5,1.5,2.5,3.5}};double sum=0;
    for(Int i=0;i<n;++i) sum+=a[i%4];
    return sum;
}
