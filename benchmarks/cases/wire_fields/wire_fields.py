def wire_fields_kernel(n):
    packets = [b'id\0\x00\x2a', b'year\0\x07\xad', b'tag\0\xff\x00', b'size\0\x00\x01']
    total = 0
    for i in range(n):
        data = packets[(i + (total >> 4)) & 3]
        pos = data.index(0)
        name = data[:pos]
        pos += 1
        value = int.from_bytes(data[pos:pos+2], 'big')
        pos += 2
        total = (total * 31 + name[0] * 3 + len(name) + value + pos) & 65535
    return total
