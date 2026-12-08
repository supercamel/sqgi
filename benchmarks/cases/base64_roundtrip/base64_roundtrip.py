def base64_roundtrip_kernel(n):
    enc_tbl = [ord(c) for c in "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"]
    dec_tbl = [0] * 128
    for k in range(64):
        dec_tbl[enc_tbl[k]] = k
    src = [0] * 24
    enc = [0] * 32
    dec = [0] * 24
    total = 0
    for i in range(n):
        for k in range(24):
            src[k] = (i * 13 + k * 7 + 33) & 127
        oi = 0
        for k in range(0, 24, 3):
            v = (src[k] << 16) | (src[k + 1] << 8) | src[k + 2]
            enc[oi] = enc_tbl[(v >> 18) & 63]
            enc[oi + 1] = enc_tbl[(v >> 12) & 63]
            enc[oi + 2] = enc_tbl[(v >> 6) & 63]
            enc[oi + 3] = enc_tbl[v & 63]
            oi += 4
        di = 0
        for k in range(0, 32, 4):
            v = (dec_tbl[enc[k]] << 18) | (dec_tbl[enc[k + 1]] << 12) | (dec_tbl[enc[k + 2]] << 6) | dec_tbl[enc[k + 3]]
            dec[di] = (v >> 16) & 255
            dec[di + 1] = (v >> 8) & 255
            dec[di + 2] = v & 255
            di += 3
        total += dec[0] + dec[11] + dec[23] + enc[0] + enc[31]
    return total
