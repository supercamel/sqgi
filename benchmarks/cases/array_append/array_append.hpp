#pragma once

BENCH_NOINLINE Int array_append(Int n) {
    std::vector<Int> values; // Deliberately grow as the other runtimes do; no reserve.
    for(Int i=0;i<n;++i) values.push_back(i%251);
    Int sum=0;for(Int i=0;i<n;++i) sum=(sum+values[i]*((i%7)+1))%1000003;
    return sum+Int(values.size())*13;
}
