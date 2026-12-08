def scalar_float_step(x, y):
    return x * 0.5 + y


def float_call_kernel(n):
    value = 0.0
    for i in range(n):
        value = scalar_float_step(value, i % 7)
    return value
