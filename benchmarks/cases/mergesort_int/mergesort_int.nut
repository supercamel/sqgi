function mergesort_int_kernel(n) {
    local N = 64
    local a = array(64, 0)
    local tmp = array(64, 0)
    local total = 0
    for (local i = 0; i < n; i++) {
        local x = (i * 1103515245 + 12345) & 0x7fffffff
        for (local k = 0; k < N; k++) {
            x = (x * 1103515245 + 12345) & 0x7fffffff
            a[k] = x & 4095
        }
        local width = 1
        while (width < N) {
            local left = 0
            while (left < N) {
                local mid = left + width
                if (mid > N) mid = N
                local right = left + width * 2
                if (right > N) right = N
                local l = left
                local r = mid
                local o = left
                while (l < mid && r < right) {
                    if (a[l] <= a[r]) tmp[o++] = a[l++]
                    else tmp[o++] = a[r++]
                }
                while (l < mid) tmp[o++] = a[l++]
                while (r < right) tmp[o++] = a[r++]
                for (local k = left; k < right; k++) a[k] = tmp[k]
                left += width * 2
            }
            width *= 2
        }
        total += a[0] + a[31] * 3 + a[63] * 5
    }
    return total
}
