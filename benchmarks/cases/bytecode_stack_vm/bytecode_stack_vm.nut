function bytecode_stack_vm_kernel(n) {
    // Opcodes: 1=PUSH, 2=ADD, 3=SUB, 4=MUL, 5=LOAD, 6=STORE, 7=LT, 8=JZ, 9=JMP, 10=HALT
    // Program computes: local0=limit, local1=0 (acc), local2=1 (k); while(k < limit) { acc += k*k + 3; k++; } return acc
    local code = [
        1, 0, 6, 1,       // 0: PUSH 0; STORE 1 (acc=0)
        1, 1, 6, 2,       // 4: PUSH 1; STORE 2 (k=1)
        5, 2, 5, 0, 7,    // 8: LOAD 2; LOAD 0; LT
        8, 30,            // 13: JZ 30
        5, 1, 5, 2, 5, 2, 4, 1, 3, 2, 2, 6, 1, // 15: acc = acc + (k*k + 3)
        5, 2, 1, 1, 2, 6, 2, // 28? wait fix indices below
        9, 8,
        5, 1, 10
    ]
    // Clean exact indices:
    // 0:1, 1:0, 2:6, 3:1
    // 4:1, 5:1, 6:6, 7:2
    // 8:5, 9:2, 10:5, 11:0, 12:7
    // 13:8, 14:37
    // 15:5, 16:1, 17:5, 18:2, 19:5, 20:2, 21:4, 22:1, 23:3, 24:2, 25:2, 26:6, 27:1
    // 28:5, 29:2, 30:1, 31:1, 32:2, 33:6, 34:2
    // 35:9, 36:8
    // 37:5, 38:1, 39:10
    code[14] = 37
    local stk = array(16, 0)
    local loc = array(4, 0)
    local total = 0
    for (local i = 0; i < n; i++) {
        loc[0] = 12 + (i & 7)
        loc[1] = 0
        loc[2] = 0
        local ip = 0
        local sp = 0
        while (true) {
            local op = code[ip++]
            if (op == 1) { stk[sp++] = code[ip++] }
            else if (op == 2) { local b = stk[--sp]; stk[sp - 1] += b }
            else if (op == 3) { local b = stk[--sp]; stk[sp - 1] -= b }
            else if (op == 4) { local b = stk[--sp]; stk[sp - 1] *= b }
            else if (op == 5) { stk[sp++] = loc[code[ip++]] }
            else if (op == 6) { loc[code[ip++]] = stk[--sp] }
            else if (op == 7) { local b = stk[--sp]; stk[sp - 1] = stk[sp - 1] < b ? 1 : 0 }
            else if (op == 8) { local tgt = code[ip++]; if (stk[--sp] == 0) ip = tgt }
            else if (op == 9) { ip = code[ip] }
            else break
        }
        total += stk[sp - 1]
    }
    return total
}
