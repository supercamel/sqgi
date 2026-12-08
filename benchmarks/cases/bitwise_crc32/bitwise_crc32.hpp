#pragma once

BENCH_NOINLINE Int bitwise_crc32(Int n) {
    uint32_t state=2463534242u;
    Int total=0;
    for(Int i=0;i<n;++i) {
        uint32_t crc=0xFFFFFFFFu;
        for(int b=0;b<8;++b) {
            state^=state<<13;
            state^=state>>17;
            state^=state<<5;
            crc^=(state&255u);
            for(int bit=0;bit<8;++bit) {
                if((crc&1u)!=0) crc=(crc>>1)^0xEDB88320u;
                else crc>>=1;
            }
        }
        crc^=0xFFFFFFFFu;
        total+=static_cast<Int>(crc&65535u);
    }
    return total;
}
