def path_normalize_kernel(n):
    paths = ["/a/./b/../cat", "/usr//lib/./x", "/../../top/", "/tmp/../a/b/c"]
    total = 0
    for i in range(n):
        s = paths[i & 3]
        parts = []
        start = 1
        for j in range(1, len(s) + 1):
            if j < len(s) and s[j] != '/':
                continue
            part = s[start:j]
            start = j + 1
            if part == '..':
                if parts:
                    parts.pop()
            elif part and part != '.':
                parts.append(part)
        path = ''
        for part in parts:
            path += '/' + part
        total = (total + len(path) * 31 + ord(path[-1])) & 0x3fffffff
    return total
