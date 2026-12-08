def rd_parse_expr(s, st):
    v = rd_parse_term(s, st)
    slen = len(s)
    while st[0] < slen:
        ch = ord(s[st[0]])
        if ch == 43:
            st[0] += 1
            v = v + rd_parse_term(s, st)
        elif ch == 45:
            st[0] += 1
            v = v - rd_parse_term(s, st)
        else:
            break
    return v


def rd_parse_term(s, st):
    v = rd_parse_factor(s, st)
    slen = len(s)
    while st[0] < slen and ord(s[st[0]]) == 42:
        st[0] += 1
        v = v * rd_parse_factor(s, st)
    return v


def rd_parse_factor(s, st):
    slen = len(s)
    if st[0] < slen and ord(s[st[0]]) == 40:
        st[0] += 1
        v = rd_parse_expr(s, st)
        if st[0] < slen and ord(s[st[0]]) == 41:
            st[0] += 1
        return v
    num = 0
    while st[0] < slen:
        ch = ord(s[st[0]])
        if ch < 48 or ch > 57:
            break
        num = num * 10 + (ch - 48)
        st[0] += 1
    return num


def recursive_descent_expr_kernel(n):
    exprs = [
        "(12+34)*5-(6+7)*8",
        "3*(4+5*(6-2))+19",
        "((2+3)*(4+5)-(6+1)*3)*2",
        "100-(3+4*5)*(2+1)+17",
    ]
    st = [0]
    total = 0
    for i in range(n):
        st[0] = 0
        v = rd_parse_expr(exprs[i & 3], st)
        total = (total + v) & 0x3fffffff
    return total
