function fsm_dispatch_kernel(n) {
    local total = 0
    for (local i = 0; i < n; i++) {
        local state = 0
        local tokens = 0
        for (local k = 0; k < 32; k++) {
            local ch = (i * 17 + k * 31 + 11) % 128
            switch (state) {
                case 0:
                    if ((ch >= 65 && ch <= 90) || (ch >= 97 && ch <= 122)) state = 1
                    else if (ch >= 48 && ch <= 57) state = 2
                    else if (ch >= 43 && ch <= 47) state = 3
                    else if (ch == 35) state = 4
                    break
                case 1:
                    if (!((ch >= 65 && ch <= 90) || (ch >= 97 && ch <= 122) || (ch >= 48 && ch <= 57))) {
                        tokens++
                        state = 0
                    }
                    break
                case 2:
                    if (!(ch >= 48 && ch <= 57)) {
                        tokens++
                        state = 0
                    }
                    break
                case 3:
                    tokens++
                    state = 0
                    break
                default:
                    if (ch < 32) {
                        tokens++
                        state = 0
                    }
                    break
            }
        }
        total += tokens * 13 + state
    }
    return total
}
