def csv_quoted_kernel(n):
    rows = ['17,"red, blue",9', '5,,alpha,2', '"x""y",6,"end"', '8,"",,32,']
    total = 0
    for i in range(n):
        s = rows[i & 3]
        quoted = False
        field = 1
        j = 0
        while j < len(s):
            c = s[j]
            j += 1
            if c == '"':
                if quoted and j < len(s) and s[j] == '"':
                    j += 1
                else:
                    quoted = not quoted
                    continue
            elif c == ',' and not quoted:
                field += 1
                continue
            total += field * ord(c)
        total = (total + field) & 0x3fffffff
    return total
