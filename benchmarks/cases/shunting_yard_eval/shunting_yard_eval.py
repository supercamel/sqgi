def shunting_yard_eval_one(expr):
    vals = [0] * 32
    ops = [0] * 32
    vtop = 0
    otop = 0
    nlen = len(expr)
    p = 0
    while p < nlen:
        c = ord(expr[p])
        if c == 32:
            p += 1
            continue
        if 48 <= c <= 57:
            num = 0
            while p < nlen and 48 <= ord(expr[p]) <= 57:
                num = num * 10 + (ord(expr[p]) - 48)
                p += 1
            vals[vtop] = num
            vtop += 1
            continue
        if c == 40:
            ops[otop] = c
            otop += 1
            p += 1
            continue
        if c == 41:
            while otop > 0 and ops[otop - 1] != 40:
                otop -= 1
                op = ops[otop]
                vtop -= 1
                b = vals[vtop]
                vtop -= 1
                a = vals[vtop]
                if op == 43:
                    vals[vtop] = a + b
                elif op == 45:
                    vals[vtop] = a - b
                elif op == 42:
                    vals[vtop] = a * b
                else:
                    vals[vtop] = int(a / b) if b != 0 else 0
                vtop += 1
            if otop > 0:
                otop -= 1
            p += 1
            continue
        prec = 2 if (c == 42 or c == 47) else 1
        while otop > 0 and ops[otop - 1] != 40:
            top_op = ops[otop - 1]
            top_prec = 2 if (top_op == 42 or top_op == 47) else 1
            if top_prec < prec:
                break
            otop -= 1
            vtop -= 1
            b = vals[vtop]
            vtop -= 1
            a = vals[vtop]
            if top_op == 43:
                vals[vtop] = a + b
            elif top_op == 45:
                vals[vtop] = a - b
            elif top_op == 42:
                vals[vtop] = a * b
            else:
                vals[vtop] = int(a / b) if b != 0 else 0
            vtop += 1
        ops[otop] = c
        otop += 1
        p += 1
    while otop > 0:
        otop -= 1
        op = ops[otop]
        vtop -= 1
        b = vals[vtop]
        vtop -= 1
        a = vals[vtop]
        if op == 43:
            vals[vtop] = a + b
        elif op == 45:
            vals[vtop] = a - b
        elif op == 42:
            vals[vtop] = a * b
        else:
            vals[vtop] = int(a / b) if b != 0 else 0
        vtop += 1
    return vals[0] if vtop > 0 else 0

def shunting_yard_eval_kernel(n):
    exprs = [
        "3 + 4 * 2 / (1 + 1) + (5 - 2) * 7",
        "(12 + 8) * (7 - 3) / 4 + 19 - 6 * 2",
        "100 / (2 + 3) + 4 * (6 + 2 * 3) - 11",
        "((15 + 5) * 3 - 10) / 5 + 8 * 4 - 7",
    ]
    total = 0
    for i in range(n):
        total += shunting_yard_eval_one(exprs[i & 3])
    return total
