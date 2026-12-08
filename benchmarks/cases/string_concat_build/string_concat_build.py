def string_concat_build_kernel(n):
    frags = ['ab', 'cde', 'f12', 'ghij', 'k9', 'lmno', 'pq34', 'rst']
    total = 0
    for i in range(n):
        s = ''
        for k in range(16):
            s += frags[(i + k) & 7]
        length = len(s)
        total += length + ord(s[0]) + ord(s[length - 1])
    return total
