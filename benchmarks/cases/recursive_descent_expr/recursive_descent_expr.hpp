#pragma once
#include <string>

namespace rd_expr_ns {
inline Int parse_expr(const std::string &s, size_t &pos);
inline Int parse_factor(const std::string &s, size_t &pos) {
    const size_t slen = s.size();
    if (pos < slen && s[pos] == '(') {
        ++pos;
        Int v = parse_expr(s, pos);
        if (pos < slen && s[pos] == ')') ++pos;
        return v;
    }
    Int num = 0;
    while (pos < slen) {
        unsigned char ch = static_cast<unsigned char>(s[pos]);
        if (ch < '0' || ch > '9') break;
        num = num * 10 + (ch - '0');
        ++pos;
    }
    return num;
}
inline Int parse_term(const std::string &s, size_t &pos) {
    Int v = parse_factor(s, pos);
    const size_t slen = s.size();
    while (pos < slen && s[pos] == '*') {
        ++pos;
        v = v * parse_factor(s, pos);
    }
    return v;
}
inline Int parse_expr(const std::string &s, size_t &pos) {
    Int v = parse_term(s, pos);
    const size_t slen = s.size();
    while (pos < slen) {
        char ch = s[pos];
        if (ch == '+') {
            ++pos;
            v = v + parse_term(s, pos);
        } else if (ch == '-') {
            ++pos;
            v = v - parse_term(s, pos);
        } else {
            break;
        }
    }
    return v;
}
} // namespace rd_expr_ns

BENCH_NOINLINE Int recursive_descent_expr(Int n) {
    const std::string exprs[4] = {
        "(12+34)*5-(6+7)*8",
        "3*(4+5*(6-2))+19",
        "((2+3)*(4+5)-(6+1)*3)*2",
        "100-(3+4*5)*(2+1)+17",
    };
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        size_t pos = 0;
        Int v = rd_expr_ns::parse_expr(exprs[i & 3], pos);
        total = (total + v) & 0x3fffffff;
    }
    return total;
}
