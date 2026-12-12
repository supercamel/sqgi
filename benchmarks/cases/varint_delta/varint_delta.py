def varint_delta_kernel(n):
    data = [2, 5, 128, 1, 145, 9, 0, 191, 203, 3, 64, 128, 128, 128, 1, 17]
    pos = value = total = 0
    for i in range(n):
        bits = shift = 0
        while True:
            b = data[pos]
            pos += 1
            bits |= (b & 127) << shift
            if b < 128:
                break
            shift += 7
        if pos == len(data):
            pos = 0
        delta = (bits >> 1) ^ -(bits & 1)
        value = (value + delta) & 0xffffff
        total = (total + value) & 0x3fffffff
    return total
