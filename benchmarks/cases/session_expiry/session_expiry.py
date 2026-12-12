def session_expiry_kernel(n):
    pending, closed = {}, {}
    total = 0
    for i in range(n):
        key = "client/" + str((i * 41 + (i >> 3)) & 255)
        if key in pending:
            if i & 3 == 0:
                hits = pending.pop(key)
                closed[key] = hits
                total = (total + 17 * hits) & 0x3fffffff
            else:
                pending[key] += 1
        else:
            pending[key] = 1
            if key in closed:
                total = (total + closed[key]) & 0x3fffffff
    return total + 257 * len(pending) + len(closed)
