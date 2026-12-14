def field_copies_kernel(n):
    cache = {'id': [1, 4], 'title': [2, 16], 'year': [3, 2]}
    names = ['id', 'year', 'title', 'other']
    total = 0
    for i in range(n):
        if i & 31 == 0:
            cache['title'] = [2, 8 + (i & 63)]
        key = names[i & 3]
        field = cache[key].copy() if key in cache else [0, 1]
        field[1] += i & 7
        total = (total * 31 + field[0] + field[1] * 3 + cache['title'][1]) & 65535
    return total
