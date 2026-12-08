def make_lcg_closure(seed):
    state = seed & 0x3fffffff

    def nxt():
        nonlocal state
        state = (state * 48271 + 12345) & 0x3fffffff
        return state

    return nxt


def make_accum_closure(init, step):
    acc = init

    def add(x):
        nonlocal acc
        acc = (acc + x * step) & 0x3fffffff
        return acc

    return add


def closure_stateful_prng_kernel(n):
    r1 = make_lcg_closure(1337)
    r2 = make_lcg_closure(424242)
    acc = make_accum_closure(7, 3)
    total = 0
    for _ in range(n):
        a = r1()
        b = r2()
        total = acc(((a ^ b) >> 8) & 1023)
    return total
