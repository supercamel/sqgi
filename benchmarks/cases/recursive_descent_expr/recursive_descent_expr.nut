function rd_parse_expr(s, st) {
    local v = rd_parse_term(s, st)
    local slen = s.len()
    while (st[0] < slen) {
        local ch = s[st[0]]
        if (ch == 43) {
            st[0] = st[0] + 1
            v = v + rd_parse_term(s, st)
        } else if (ch == 45) {
            st[0] = st[0] + 1
            v = v - rd_parse_term(s, st)
        } else {
            break
        }
    }
    return v
}

function rd_parse_term(s, st) {
    local v = rd_parse_factor(s, st)
    local slen = s.len()
    while (st[0] < slen && s[st[0]] == 42) {
        st[0] = st[0] + 1
        v = v * rd_parse_factor(s, st)
    }
    return v
}

function rd_parse_factor(s, st) {
    local slen = s.len()
    if (st[0] < slen && s[st[0]] == 40) {
        st[0] = st[0] + 1
        local v = rd_parse_expr(s, st)
        if (st[0] < slen && s[st[0]] == 41) st[0] = st[0] + 1
        return v
    }
    local num = 0
    while (st[0] < slen) {
        local ch = s[st[0]]
        if (ch < 48 || ch > 57) break
        num = num * 10 + (ch - 48)
        st[0] = st[0] + 1
    }
    return num
}

function recursive_descent_expr_kernel(n) {
    local exprs = [
        "(12+34)*5-(6+7)*8",
        "3*(4+5*(6-2))+19",
        "((2+3)*(4+5)-(6+1)*3)*2",
        "100-(3+4*5)*(2+1)+17"
    ]
    local st = [0]
    local total = 0
    for (local i = 0; i < n; i++) {
        st[0] = 0
        local v = rd_parse_expr(exprs[i & 3], st)
        total = (total + v) & 0x3fffffff
    }
    return total
}
