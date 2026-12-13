def make_integrator(seed, weight):
    state = seed

    def update(sample):
        nonlocal state
        state = (state * weight + sample) & 65535
        return state

    return update


def dual_integrator_kernel(n):
    left = make_integrator(13, 3)
    right = make_integrator(91, 5)
    total = 0
    for i in range(n):
        update = left if (i & 4) == 0 else right
        total += update(i & 255)
    return total + left(0) - right(0)
