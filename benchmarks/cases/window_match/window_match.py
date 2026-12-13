def window_match_kernel(n):
    start, total = 209, 0
    for i in range(n):
        tick = ((i * 71 + 17) ^ (i >> 5)) & 255
        stop = (start + 45) & 255
        inside = ((tick >= start and tick < stop) or
                  (stop < start and (tick >= start or tick < stop)))
        if inside:
            total = (total + tick + 1) & 0x3fffffff
        start = (start + (13 if inside else 3)) & 255
    return total + start
