#pragma once

double scalar_float_step(double x, double y) { return x*0.5+y; }
BENCH_NOINLINE double float_call(Int n) {
    double value=0; for(Int i=0;i<n;++i) value=scalar_float_step(value,double(i%7)); return value;
}
