def undo_history_kernel(n):
    head = None
    total = 0
    for i in range(n):
        if (i & 127) == 0:
            head = None
        if head is not None and (i & 7) >= 6:
            head = head['prev']
        else:
            old = 0 if head is None else head['value']
            head = {'value': (old * 13 + i) & 65535, 'prev': head}
        if head is not None:
            total = (total + head['value']) & 0x3fffffff
    return total
