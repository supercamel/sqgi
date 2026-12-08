#pragma once

struct AffineClosure { Int scale,bias; Int operator()(Int x) const { return x*scale+bias; } };

BENCH_NOINLINE Int closure_map_reduce(Int n) {
    AffineClosure f1{3,7},f2{5,-2};
    Int total=0;
    for(Int i=0;i<n;++i) {
        Int offset=i%11;
        const AffineClosure &fn=(i&1)==0?f1:f2;
        Int s=0;
        for(int k=0;k<16;++k) s+=fn(offset+k);
        total+=s;
    }
    return total;
}
