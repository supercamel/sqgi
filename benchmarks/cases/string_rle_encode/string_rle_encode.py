def string_rle_encode_kernel(n):
    inputs = [
        'aaabbbbbccdddddeeeffggggg',
        'zzzzzyyyyxxxwwvvuuuuutttt',
        'aabbaabbaabbaabbaabb',
        'mmmmmmmnnnnnnnnooooooo',
    ]
    total = 0
    for i in range(n):
        s = inputs[i & 3]
        length = len(s)
        out = ''
        k = 0
        while k < length:
            ch = s[k]
            run = 1
            while k + run < length and s[k + run] == ch:
                run += 1
            out += ch + str(run)
            k += run
        total += len(out) * 7 + ord(out[0]) + ord(out[-1])
    return total
