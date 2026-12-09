def dp_clamp_scale(v, lo=0, hi=255, mult=3):
    if v < lo:
        v = lo
    if v > hi:
        v = hi
    return v * mult


def dp_var_mix(seed, *args):
    acc = seed
    for i, val in enumerate(args):
        acc = (acc * 5 + val + i) & 0x3fffffff
    return acc


def default_params_varargs_kernel(n):
    total = 0
    for i in range(n):
        x = (i * 19) & 511
        a = dp_clamp_scale(x)
        b = dp_clamp_scale(x, 20)
        c = dp_clamp_scale(x, 10, 120, 2)
        d = dp_var_mix(i & 31, a & 63, b & 63)
        e = dp_var_mix(d & 63, a & 31, b & 31, c & 31, i & 15)
        total = (total + a + b + c + d + e) & 0x3fffffff
    return total
