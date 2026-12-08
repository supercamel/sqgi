inline Int shunting_yard_eval_one(const char *expr, Int len) {
    Int vals[32] = {};
    Int ops[32] = {};
    Int vtop = 0, otop = 0;
    Int p = 0;
    while (p < len) {
        Int c = static_cast<unsigned char>(expr[p]);
        if (c == 32) { p++; continue; }
        if (c >= 48 && c <= 57) {
            Int num = 0;
            while (p < len && expr[p] >= '0' && expr[p] <= '9') {
                num = num * 10 + (expr[p] - '0');
                p++;
            }
            vals[vtop++] = num;
            continue;
        }
        if (c == 40) { ops[otop++] = c; p++; continue; }
        if (c == 41) {
            while (otop > 0 && ops[otop - 1] != 40) {
                Int op = ops[--otop];
                Int b = vals[--vtop], a = vals[--vtop];
                if (op == 43) vals[vtop++] = a + b;
                else if (op == 45) vals[vtop++] = a - b;
                else if (op == 42) vals[vtop++] = a * b;
                else vals[vtop++] = b != 0 ? a / b : 0;
            }
            if (otop > 0) otop--;
            p++;
            continue;
        }
        Int prec = (c == 42 || c == 47) ? 2 : 1;
        while (otop > 0 && ops[otop - 1] != 40) {
            Int top_op = ops[otop - 1];
            Int top_prec = (top_op == 42 || top_op == 47) ? 2 : 1;
            if (top_prec < prec) break;
            otop--;
            Int b = vals[--vtop], a = vals[--vtop];
            if (top_op == 43) vals[vtop++] = a + b;
            else if (top_op == 45) vals[vtop++] = a - b;
            else if (top_op == 42) vals[vtop++] = a * b;
            else vals[vtop++] = b != 0 ? a / b : 0;
        }
        ops[otop++] = c;
        p++;
    }
    while (otop > 0) {
        Int op = ops[--otop];
        Int b = vals[--vtop], a = vals[--vtop];
        if (op == 43) vals[vtop++] = a + b;
        else if (op == 45) vals[vtop++] = a - b;
        else if (op == 42) vals[vtop++] = a * b;
        else vals[vtop++] = b != 0 ? a / b : 0;
    }
    return vtop > 0 ? vals[0] : 0;
}

inline Int shunting_yard_eval(Int n) {
    static const std::string exprs[4] = {
        "3 + 4 * 2 / (1 + 1) + (5 - 2) * 7",
        "(12 + 8) * (7 - 3) / 4 + 19 - 6 * 2",
        "100 / (2 + 3) + 4 * (6 + 2 * 3) - 11",
        "((15 + 5) * 3 - 10) / 5 + 8 * 4 - 7"
    };
    Int total = 0;
    for (Int i = 0; i < n; i++) {
        const std::string &e = exprs[i & 3];
        total += shunting_yard_eval_one(e.data(), static_cast<Int>(e.size()));
    }
    return total;
}
