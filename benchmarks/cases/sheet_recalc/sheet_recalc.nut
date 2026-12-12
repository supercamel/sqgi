function sheet_recalc_kernel(n) {
    // Four layers of 32 cells. Each formula reads two adjacent cells above.
    // Enqueue dependents in breadth-first order, coalescing duplicate work.
    local values = array(128, 0)
    local queued = array(128, false)
    local sum = 0
    for (local i = 0; i < n; i++) {
        local col = (i * 13) & 31
        values[col] = (i * 17 + 1) & 255
        local work = [col]
        for (local p = 0; p < work.len(); p++) {
            local k = work[p]
            if (k >= 32) {
                local left = k - 32
                local right = (k & 31) == 31 ? left - 31 : left + 1
                values[k] = (values[left] * 3 + values[right]) & 65535
                queued[k] = false
            }
            if (k >= 96) continue
            local other = (k & 31) == 0 ? k + 63 : k + 31
            if (!queued[k+32]) {
                work.append(k+32)
                queued[k+32] = true
            }
            if (!queued[other]) {
                work.append(other)
                queued[other] = true
            }
        }
        sum = (sum + values[96 + col] + values[96 + ((col + 29) & 31)]) & 0x3fffffff
    }
    return sum
}
