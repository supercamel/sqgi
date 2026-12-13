def stack_fold_kernel(n):
    stack = []
    view = stack
    total = 0
    for i in range(n):
        value = ((i * 59) ^ (i >> 3)) & 1023
        stack.append(value)
        if (value & 63) == 7 or len(view) >= 96:
            while view:
                total = (total * 31 + stack.pop()) & 0x3fffffff
    while view:
        total = (total * 31 + stack.pop()) & 0x3fffffff
    return total
