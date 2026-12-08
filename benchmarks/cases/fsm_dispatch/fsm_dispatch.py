def fsm_dispatch_kernel(n):
    total = 0
    for i in range(n):
        state = 0
        tokens = 0
        for k in range(32):
            ch = (i * 17 + k * 31 + 11) % 128
            if state == 0:
                if (65 <= ch <= 90) or (97 <= ch <= 122):
                    state = 1
                elif 48 <= ch <= 57:
                    state = 2
                elif 43 <= ch <= 47:
                    state = 3
                elif ch == 35:
                    state = 4
            elif state == 1:
                if not ((65 <= ch <= 90) or (97 <= ch <= 122) or (48 <= ch <= 57)):
                    tokens += 1
                    state = 0
            elif state == 2:
                if not (48 <= ch <= 57):
                    tokens += 1
                    state = 0
            elif state == 3:
                tokens += 1
                state = 0
            else:
                if ch < 32:
                    tokens += 1
                    state = 0
        total += tokens * 13 + state
    return total
