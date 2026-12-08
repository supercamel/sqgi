#pragma once

BENCH_NOINLINE Int string_hash_parse(Int n) {
    static const char *words[8]={"alpha123","beta4567","gamma89","delta0123","eps9999","zeta42","eta1024","theta777"};
    Int total=0;
    for(Int i=0;i<n;++i) {
        const char *s=words[i&7];
        uint32_t h=2166136261u;
        Int num=0;
        for(const char *p=s;*p;++p) {
            uint32_t ch=static_cast<unsigned char>(*p);
            h=((h^ch)*16777619u)&0x7FFFFFFFu;
            if(ch>=48u&&ch<=57u) num=num*10+static_cast<Int>(ch-48u);
        }
        total+=static_cast<Int>(h&65535u)+num;
    }
    return total;
}
