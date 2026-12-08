#pragma once

BENCH_NOINLINE Int string_slice_search(Int n) {
    static const std::string records[4] = {
        "id=42;name=sqgi;score=987;flag=1;mode=fast;",
        "id=105;name=llvm;score=1234;flag=0;mode=opt;",
        "id=7;name=jit;score=555;flag=1;mode=native;",
        "id=888;name=bench;score=42;flag=0;mode=test;"
    };
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        const std::string &rec = records[i & 3];
        std::size_t pos = 0;
        const std::size_t rlen = rec.size();
        while (pos < rlen) {
            std::size_t eq = rec.find('=', pos);
            if (eq == std::string::npos) break;
            std::size_t semi = rec.find(';', eq + 1);
            if (semi == std::string::npos) break;
            std::string key = rec.substr(pos, eq - pos);
            std::string val = rec.substr(eq + 1, semi - eq - 1);
            total += static_cast<Int>(key.size()) * 3 + static_cast<Int>(val.size()) * 5
                   + static_cast<unsigned char>(key[0]) + static_cast<unsigned char>(val[0]);
            pos = semi + 1;
        }
    }
    return total;
}
