def make_affine_closure(scale, bias):
    return lambda x: x * scale + bias


def apply_sum16(offset, fn):
    s = 0
    for k in range(16):
        s += fn(offset + k)
    return s


def closure_map_reduce_kernel(n):
    f1 = make_affine_closure(3, 7)
    f2 = make_affine_closure(5, -2)
    total = 0
    for i in range(n):
        total += apply_sum16(i % 11, f1 if (i & 1) == 0 else f2)
    return total
