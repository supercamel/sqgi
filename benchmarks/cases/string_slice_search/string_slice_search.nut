function string_slice_search_kernel(n) {
    local records = [
        "id=42;name=sqgi;score=987;flag=1;mode=fast;",
        "id=105;name=llvm;score=1234;flag=0;mode=opt;",
        "id=7;name=jit;score=555;flag=1;mode=native;",
        "id=888;name=bench;score=42;flag=0;mode=test;"
    ]
    local total = 0
    for (local i = 0; i < n; i++) {
        local rec = records[i & 3]
        local pos = 0
        local rlen = rec.len()
        while (pos < rlen) {
            local eq = rec.find("=", pos)
            if (eq == null) break
            local semi = rec.find(";", eq + 1)
            if (semi == null) break
            local key = rec.slice(pos, eq)
            local val = rec.slice(eq + 1, semi)
            total += key.len() * 3 + val.len() * 5 + key[0] + val[0]
            pos = semi + 1
        }
    }
    return total
}
