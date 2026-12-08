#pragma once

static Int tak_rec(Int x,Int y,Int z) {
    if(y>=x) return z;
    return tak_rec(tak_rec(x-1,y,z),tak_rec(y-1,z,x),tak_rec(z-1,x,y));
}

BENCH_NOINLINE Int recursive_tak(Int n) {
    Int total=0;
    for(Int i=0;i<n;++i) total+=tak_rec(6+(i%3),3,0);
    return total;
}
