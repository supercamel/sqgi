#pragma once

BENCH_NOINLINE Int sieve_primes(Int n) {
    Int flags[64]={};
    Int total=0;
    for(Int i=0;i<n;++i) {
        Int limit=48+(i%17);
        for(Int k=0;k<limit;++k) flags[k]=1;
        flags[0]=0;flags[1]=0;
        for(Int p=2;p*p<limit;++p) {
            if(flags[p]) {
                for(Int m=p*p;m<limit;m+=p) flags[m]=0;
            }
        }
        for(Int k=2;k<limit;++k) if(flags[k]) total+=k;
    }
    return total;
}
