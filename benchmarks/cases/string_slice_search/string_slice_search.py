def string_slice_search_kernel(n):
    records = [
        'id=42;name=sqgi;score=987;flag=1;mode=fast;',
        'id=105;name=llvm;score=1234;flag=0;mode=opt;',
        'id=7;name=jit;score=555;flag=1;mode=native;',
        'id=888;name=bench;score=42;flag=0;mode=test;',
    ]
    total = 0
    for i in range(n):
        rec = records[i & 3]
        pos = 0
        rlen = len(rec)
        while pos < rlen:
            eq = rec.find('=', pos)
            if eq < 0:
                break
            semi = rec.find(';', eq + 1)
            if semi < 0:
                break
            key = rec[pos:eq]
            val = rec[eq + 1:semi]
            total += len(key) * 3 + len(val) * 5 + ord(key[0]) + ord(val[0])
            pos = semi + 1
    return total
