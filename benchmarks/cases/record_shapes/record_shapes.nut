function record_shapes_kernel(n) {
    local rows = [
        {v=1}, {v=2, tax=3}, {id=4, v=3}, {tax=7, v=4, id=1},
        {kind=3, id=7, v=5}, {v=6, kind=2, tax=5}, {v=7, id=2}, {id=1, tax=6, v=8}
    ]
    local sum = 0
    for (local i = 0; i < n; i++) {
        local row = rows[(i ^ (i >> 3)) & 7]
        local fee = ("tax" in row) ? row.tax : 0
        local v = (row.v * 3 + fee + i) & 1023
        row.v = v
        sum = (sum + v) & 0x3fffffff
    }
    return sum
}
