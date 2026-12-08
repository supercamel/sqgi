inline Int bytecode_stack_vm(Int n) {
    static constexpr Int code[40] = {
        1, 0, 6, 1,
        1, 1, 6, 2,
        5, 2, 5, 0, 7,
        8, 37,
        5, 1, 5, 2, 5, 2, 4, 1, 3, 2, 2, 6, 1,
        5, 2, 1, 1, 2, 6, 2,
        9, 8,
        5, 1, 10
    };
    Int stk[16] = {};
    Int loc[4] = {};
    Int total = 0;
    for (Int i = 0; i < n; i++) {
        loc[0] = 12 + (i & 7);
        loc[1] = 0;
        loc[2] = 0;
        Int ip = 0, sp = 0;
        while (true) {
            Int op = code[ip++];
            if (op == 1) { stk[sp++] = code[ip++]; }
            else if (op == 2) { Int b = stk[--sp]; stk[sp - 1] += b; }
            else if (op == 3) { Int b = stk[--sp]; stk[sp - 1] -= b; }
            else if (op == 4) { Int b = stk[--sp]; stk[sp - 1] *= b; }
            else if (op == 5) { stk[sp++] = loc[code[ip++]]; }
            else if (op == 6) { loc[code[ip++]] = stk[--sp]; }
            else if (op == 7) { Int b = stk[--sp]; stk[sp - 1] = stk[sp - 1] < b ? 1 : 0; }
            else if (op == 8) { Int tgt = code[ip++]; if (stk[--sp] == 0) ip = tgt; }
            else if (op == 9) { ip = code[ip]; }
            else break;
        }
        total += stk[sp - 1];
    }
    return total;
}
