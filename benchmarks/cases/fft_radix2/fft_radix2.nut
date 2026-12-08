function fft_radix2_kernel(n) {
    local re = array(16, 0.0)
    local im = array(16, 0.0)
    local total = 0.0
    local pi2 = 6.283185307179586
    for (local iter = 0; iter < n; iter++) {
        local phase = (iter % 19) * 0.1
        for (local k = 0; k < 16; k++) {
            re[k] = sin(phase + k * 0.39269908169872414) + 0.5 * cos(k * 0.7853981633974483)
            im[k] = 0.0
        }
        local j = 0
        for (local i = 1; i < 16; i++) {
            local bit = 8
            while ((j & bit) != 0) {
                j = j ^ bit
                bit = bit >> 1
            }
            j = j ^ bit
            if (i < j) {
                local tr = re[i]; re[i] = re[j]; re[j] = tr
                local ti = im[i]; im[i] = im[j]; im[j] = ti
            }
        }
        local len = 2
        while (len <= 16) {
            local ang = -pi2 / len.tofloat()
            local wlen_r = cos(ang)
            local wlen_i = sin(ang)
            local half = len >> 1
            for (local i = 0; i < 16; i += len) {
                local wr = 1.0
                local wi = 0.0
                for (local k = 0; k < half; k++) {
                    local u_r = re[i + k]
                    local u_i = im[i + k]
                    local v_r = re[i + k + half] * wr - im[i + k + half] * wi
                    local v_i = re[i + k + half] * wi + im[i + k + half] * wr
                    re[i + k] = u_r + v_r
                    im[i + k] = u_i + v_i
                    re[i + k + half] = u_r - v_r
                    im[i + k + half] = u_i - v_i
                    local nwr = wr * wlen_r - wi * wlen_i
                    wi = wr * wlen_i + wi * wlen_r
                    wr = nwr
                }
            }
            len = len << 1
        }
        total += re[1] * re[1] + im[1] * im[1] + re[3] * 0.25
    }
    return total
}
