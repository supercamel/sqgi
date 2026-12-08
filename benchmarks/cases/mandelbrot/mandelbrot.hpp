#pragma once

BENCH_NOINLINE Int mandelbrot(Int n) {
    Int total=0;
    for(Int i=0;i<n;++i) {
        double cx=-2.0+double(i%64)*0.046875;
        double cy=-1.2+double((i/64)%64)*0.0375;
        double zx=0.0,zy=0.0;
        Int k=0;
        while(k<32 && zx*zx+zy*zy<=4.0) {
            double nx=zx*zx-zy*zy+cx;
            zy=2.0*zx*zy+cy;
            zx=nx;
            ++k;
        }
        total+=k;
    }
    return total;
}
