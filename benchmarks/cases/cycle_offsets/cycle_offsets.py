def score_cycle(count, period):
    score = 0
    for i in range(count):
        delta = i - 17
        # Squirrel integer remainder follows the sign of the dividend.
        offset = delta % period if delta >= 0 else -((-delta) % period)
        score = (score + offset * ((i & 7) + 1)) & 0x3fffffff
    return score


def cycle_offsets_kernel(n):
    first = n // 2
    return score_cycle(first, 128) + score_cycle(n - first, 131)
