def refill_rows(rows, n, width, start):
    used = 0
    for i in range(n):
        r = rows[(i * 11 + start) % width]
        r['credit'] = (r['credit'] + r['rate'] + (i & 15)) & 4095
        r['ticks'] += 1
        used = (used + (r['credit'] >> 3) * r['ticks']) & 0x3fffffff
    return used


def quota_refill_kernel(n):
    rows = []
    for k in range(29):
        if k % 3 == 0:
            rows.append(dict(rate=k + 7, credit=k, ticks=0))
        else:
            rows.append(dict(ticks=0, credit=k, rate=k + 7))
    score = refill_rows(rows, n, len(rows), 9)
    return score + sum(r['credit'] + r['ticks'] for r in rows)
