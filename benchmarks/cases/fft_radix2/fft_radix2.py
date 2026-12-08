import math

def fft_radix2_kernel(n):
    re = [0.0] * 16
    im = [0.0] * 16
    total = 0.0
    pi2 = 6.283185307179586
    for iter_ in range(n):
        phase = (iter_ % 19) * 0.1
        for k in range(16):
            re[k] = math.sin(phase + k * 0.39269908169872414) + 0.5 * math.cos(k * 0.7853981633974483)
            im[k] = 0.0
        j = 0
        for i in range(1, 16):
            bit = 8
            while (j & bit) != 0:
                j ^= bit
                bit >>= 1
            j ^= bit
            if i < j:
                re[i], re[j] = re[j], re[i]
                im[i], im[j] = im[j], im[i]
        length = 2
        while length <= 16:
            ang = -pi2 / length
            wlen_r = math.cos(ang)
            wlen_i = math.sin(ang)
            half = length >> 1
            for i in range(0, 16, length):
                wr = 1.0
                wi = 0.0
                for k in range(half):
                    u_r = re[i + k]
                    u_i = im[i + k]
                    v_r = re[i + k + half] * wr - im[i + k + half] * wi
                    v_i = re[i + k + half] * wi + im[i + k + half] * wr
                    re[i + k] = u_r + v_r
                    im[i + k] = u_i + v_i
                    re[i + k + half] = u_r - v_r
                    im[i + k + half] = u_i - v_i
                    nwr = wr * wlen_r - wi * wlen_i
                    wi = wr * wlen_i + wi * wlen_r
                    wr = nwr
            length <<= 1
        total += re[1] * re[1] + im[1] * im[1] + re[3] * 0.25
    return total
