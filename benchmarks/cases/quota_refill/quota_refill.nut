// Visit the ring in strides. Rows may have unrelated table layouts.
function refill_rows(rows, n, width, start) {
    local used = 0
    for (local i = 0; i < n; ++i) {
        local r = rows[(i * 11 + start) % width]
        r.credit = (r.credit + r.rate + (i & 15)) & 4095
        r.ticks++
        used = (used + (r.credit >> 3) * r.ticks) & 0x3fffffff
    }
    return used
}

function quota_refill_kernel(n) {
    local rows = []
    for (local k = 0; k < 29; ++k) {
        if (k % 3 == 0) rows.append({ rate = k + 7, credit = k, ticks = 0 })
        else rows.append({ ticks = 0, credit = k, rate = k + 7 })
    }
    local score = refill_rows(rows, n, rows.len(), 9)
    foreach (r in rows) score += r.credit + r.ticks
    return score
}
