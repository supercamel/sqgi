def header_tokens_kernel(n):
    allowed = [True] * 127
    allowed[58] = False

    def accepts(s):
        for c in s:
            if c < 33 or c > 126 or not allowed[c]:
                return False
        return True

    names = [b'Accept', b'Host', b'Bad Name', b'Cache-Control', b'X:Id', b'\tA', b'Date\0X', b'X-Test']
    total = 0
    for i in range(n):
        if i & 31 == 0:
            allowed[45] = not allowed[45]
        name = names[(i * 5) & 7]
        total = (total * 33 + (len(name) if accepts(name) else 17) + (i & 3)) & 65535
    return total
