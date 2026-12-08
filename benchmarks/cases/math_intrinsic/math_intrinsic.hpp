#pragma once

BENCH_NOINLINE double math_intrinsic(Int n) {
    double total=0;
    for(Int i=0;i<n;++i) {
        double x=double(i%97+1);
        total+=std::sqrt(x)+std::sin(0.0)+std::cos(0.0);
        total+=std::fabs(-3.5)+std::floor(1.75)+std::ceil(1.25);
        total+=std::pow(1.0001,double(i%5));
    }
    return total;
}
