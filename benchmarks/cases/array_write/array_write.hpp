#pragma once

BENCH_NOINLINE Int array_write(Int n) {
    std::array<Int,8> values{};
    for(Int i=0;i<n;++i) {Int slot=i%8;values[slot]=(values[slot]+i*5+slot)%1000003;}
    Int sum=0;for(Int i=0;i<8;++i) sum=(sum+values[i]*(i+3))%1000003;
    return sum;
}
