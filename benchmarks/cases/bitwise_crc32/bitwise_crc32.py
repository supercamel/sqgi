def bitwise_crc32_kernel(n):
    state = 2463534242
    total = 0
    for _ in range(n):
        crc = 0xFFFFFFFF
        for _ in range(8):
            state = (state ^ ((state << 13) & 0xFFFFFFFF)) & 0xFFFFFFFF
            state = (state ^ (state >> 17)) & 0xFFFFFFFF
            state = (state ^ ((state << 5) & 0xFFFFFFFF)) & 0xFFFFFFFF
            crc = (crc ^ (state & 255)) & 0xFFFFFFFF
            for _ in range(8):
                if (crc & 1) != 0:
                    crc = ((crc >> 1) ^ 0xEDB88320) & 0xFFFFFFFF
                else:
                    crc >>= 1
        crc = (crc ^ 0xFFFFFFFF) & 0xFFFFFFFF
        total += crc & 65535
    return total
