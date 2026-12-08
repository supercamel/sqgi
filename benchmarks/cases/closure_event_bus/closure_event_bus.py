def closure_event_bus_kernel(n):
    c0 = 1
    c1 = 5
    c2 = 13
    c3 = 29

    def f0(v):
        nonlocal c0
        c0 = (c0 + v * 3) & 0x3fffffff
        return c0

    def f1(v):
        nonlocal c1
        c1 = (c1 ^ (v * 7 + 1)) & 0x3fffffff
        return c1

    def f2(v):
        nonlocal c2
        c2 = (c2 + ((v + 11) >> 1)) & 0x3fffffff
        return c2

    def f3(v):
        nonlocal c3
        c3 = (c3 + v * v + 1) & 0x3fffffff
        return c3

    handlers = [f0, f1, f2, f3]
    total = 0
    for i in range(n):
        h1 = handlers[i & 3]
        h2 = handlers[(i * 3 + 1) & 3]
        total = (total + h1(i & 63) + h2((i >> 2) & 31)) & 0x3fffffff
    return total
