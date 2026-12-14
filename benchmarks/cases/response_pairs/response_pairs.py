def response_pairs_kernel(n):
    fields = []
    total = 0
    for i in range(n):
        if i & 7 == 0:
            fields.clear()
        fields.append(['id', i & 255])
        fields.append(['year', 1900 + (i & 127)])
        index = 2 * (i & 7)
        a, b = fields[index], fields[index + 1]
        a[1] += 1
        total = (total * 17 + len(a[0]) + a[1] * 7 + b[1] + fields[0][1]) & 65535
    return total + len(fields)
