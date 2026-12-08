function shunting_yard_eval_one(expr) {
    local vals = array(32, 0)
    local ops = array(32, 0)
    local vtop = 0
    local otop = 0
    local len = expr.len()
    local p = 0
    while (p < len) {
        local c = expr[p]
        if (c == 32) {
            p++
            continue
        }
        if (c >= 48 && c <= 57) {
            local num = 0
            while (p < len && expr[p] >= 48 && expr[p] <= 57) {
                num = num * 10 + (expr[p] - 48)
                p++
            }
            vals[vtop++] = num
            continue
        }
        if (c == 40) {
            ops[otop++] = c
            p++
            continue
        }
        if (c == 41) {
            while (otop > 0 && ops[otop - 1] != 40) {
                local op = ops[--otop]
                local b = vals[--vtop]
                local a = vals[--vtop]
                if (op == 43) vals[vtop++] = a + b
                else if (op == 45) vals[vtop++] = a - b
                else if (op == 42) vals[vtop++] = a * b
                else vals[vtop++] = b != 0 ? a / b : 0
            }
            if (otop > 0) otop--
            p++
            continue
        }
        local prec = (c == 42 || c == 47) ? 2 : 1
        while (otop > 0 && ops[otop - 1] != 40) {
            local top_op = ops[otop - 1]
            local top_prec = (top_op == 42 || top_op == 47) ? 2 : 1
            if (top_prec < prec) break
            otop--
            local b = vals[--vtop]
            local a = vals[--vtop]
            if (top_op == 43) vals[vtop++] = a + b
            else if (top_op == 45) vals[vtop++] = a - b
            else if (top_op == 42) vals[vtop++] = a * b
            else vals[vtop++] = b != 0 ? a / b : 0
        }
        ops[otop++] = c
        p++
    }
    while (otop > 0) {
        local op = ops[--otop]
        local b = vals[--vtop]
        local a = vals[--vtop]
        if (op == 43) vals[vtop++] = a + b
        else if (op == 45) vals[vtop++] = a - b
        else if (op == 42) vals[vtop++] = a * b
        else vals[vtop++] = b != 0 ? a / b : 0
    }
    return vtop > 0 ? vals[0] : 0
}

function shunting_yard_eval_kernel(n) {
    local exprs = [
        "3 + 4 * 2 / (1 + 1) + (5 - 2) * 7",
        "(12 + 8) * (7 - 3) / 4 + 19 - 6 * 2",
        "100 / (2 + 3) + 4 * (6 + 2 * 3) - 11",
        "((15 + 5) * 3 - 10) / 5 + 8 * 4 - 7"
    ]
    local total = 0
    for (local i = 0; i < n; i++) {
        total += shunting_yard_eval_one(exprs[i & 3])
    }
    return total
}
