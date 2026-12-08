def bytecode_stack_vm_kernel(n):
    code = [
        1, 0, 6, 1,
        1, 1, 6, 2,
        5, 2, 5, 0, 7,
        8, 37,
        5, 1, 5, 2, 5, 2, 4, 1, 3, 2, 2, 6, 1,
        5, 2, 1, 1, 2, 6, 2,
        9, 8,
        5, 1, 10,
    ]
    stk = [0] * 16
    loc = [0, 0, 0, 0]
    total = 0
    for i in range(n):
        loc[0] = 12 + (i & 7)
        loc[1] = 0
        loc[2] = 0
        ip = 0
        sp = 0
        while True:
            op = code[ip]
            ip += 1
            if op == 1:
                stk[sp] = code[ip]
                ip += 1
                sp += 1
            elif op == 2:
                sp -= 1
                stk[sp - 1] += stk[sp]
            elif op == 3:
                sp -= 1
                stk[sp - 1] -= stk[sp]
            elif op == 4:
                sp -= 1
                stk[sp - 1] *= stk[sp]
            elif op == 5:
                stk[sp] = loc[code[ip]]
                ip += 1
                sp += 1
            elif op == 6:
                sp -= 1
                loc[code[ip]] = stk[sp]
                ip += 1
            elif op == 7:
                sp -= 1
                stk[sp - 1] = 1 if stk[sp - 1] < stk[sp] else 0
            elif op == 8:
                tgt = code[ip]
                ip += 1
                sp -= 1
                if stk[sp] == 0:
                    ip = tgt
            elif op == 9:
                ip = code[ip]
            else:
                break
        total += stk[sp - 1]
    return total
