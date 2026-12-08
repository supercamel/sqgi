#pragma once

BENCH_NOINLINE double math_variable(Int n) {
    double total=0;
    for(Int i=0;i<n;++i) {
        double x=double(i%97+1)*0.01;
        total+=std::sqrt(x)+std::sin(x)+std::cos(x)+std::log(x)+std::atan2(x,0.75)+std::pow(x,1.125);
    }
    return total;
}
