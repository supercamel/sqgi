def string_hash_parse_kernel(n):
    words = ['alpha123', 'beta4567', 'gamma89', 'delta0123', 'eps9999', 'zeta42', 'eta1024', 'theta777']
    total = 0
    for i in range(n):
        s = words[i & 7]
        h = 2166136261
        num = 0
        for ch_s in s:
            ch = ord(ch_s)
            h = ((h ^ ch) * 16777619) & 0x7FFFFFFF
            if 48 <= ch <= 57:
                num = num * 10 + (ch - 48)
        total += (h & 65535) + num
    return total
