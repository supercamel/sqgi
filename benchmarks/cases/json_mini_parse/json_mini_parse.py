def json_skip_ws(s, p, nlen):
    while p < nlen:
        c = ord(s[p])
        if c == 32 or c == 9 or c == 10 or c == 13:
            p += 1
        else:
            break
    return p

def json_parse_value(s, st, nlen):
    p = json_skip_ws(s, st[0], nlen)
    st[0] = p
    if p >= nlen:
        return 0
    c = ord(s[p])
    if c == 123:
        st[0] = p + 1
        h = 17
        while True:
            p = json_skip_ws(s, st[0], nlen)
            st[0] = p
            if p >= nlen or ord(s[p]) == 125:
                st[0] = p + 1
                break
            kh = json_parse_value(s, st, nlen)
            p = json_skip_ws(s, st[0], nlen)
            if p < nlen and ord(s[p]) == 58:
                p += 1
            st[0] = p
            vh = json_parse_value(s, st, nlen)
            h = (h * 31 + kh * 7 + vh) & 0x3fffffff
            p = json_skip_ws(s, st[0], nlen)
            if p < nlen and ord(s[p]) == 44:
                st[0] = p + 1
            else:
                st[0] = p + 1
                break
        return h
    if c == 91:
        st[0] = p + 1
        h = 23
        while True:
            p = json_skip_ws(s, st[0], nlen)
            st[0] = p
            if p >= nlen or ord(s[p]) == 93:
                st[0] = p + 1
                break
            vh = json_parse_value(s, st, nlen)
            h = (h * 29 + vh) & 0x3fffffff
            p = json_skip_ws(s, st[0], nlen)
            if p < nlen and ord(s[p]) == 44:
                st[0] = p + 1
            else:
                st[0] = p + 1
                break
        return h
    if c == 34:
        p += 1
        h = 0
        while p < nlen:
            ch = ord(s[p])
            if ch == 92 and p + 1 < nlen:
                p += 1
                h = (h * 13 + ord(s[p])) & 0x3fffffff
                p += 1
                continue
            if ch == 34:
                p += 1
                break
            h = (h * 13 + ch) & 0x3fffffff
            p += 1
        st[0] = p
        return h
    if c == 116:
        st[0] = p + 4
        return 101
    if c == 102:
        st[0] = p + 5
        return 102
    if c == 110:
        st[0] = p + 4
        return 103
    neg = 0
    if c == 45:
        neg = 1
        p += 1
    num = 0
    while p < nlen and 48 <= ord(s[p]) <= 57:
        num = num * 10 + (ord(s[p]) - 48)
        p += 1
    st[0] = p
    return -num if neg else num

def json_mini_parse_kernel(n):
    docs = [
        '{"id":42,"ok":true,"tags":["jit","llvm"],"meta":{"v":3,"n":null}}',
        '{"user":"sam","scores":[10,25,-7,99],"active":false,"esc":"a\\"b"}',
        '[{"x":1,"y":2},{"x":3,"y":4},{"x":5,"y":6}]',
        '{"cfg":{"mode":"fast","threads":8,"flags":[true,false,null]}}',
    ]
    st = [0]
    total = 0
    for i in range(n):
        d = docs[i & 3]
        st[0] = 0
        total = (total + json_parse_value(d, st, len(d))) & 0x3fffffff
    return total
