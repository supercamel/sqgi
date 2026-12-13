function order_amendments_kernel(n) {
    local orders = {}, settled = 0
    for (local i = 0; i < n; ++i) {
        local id = (i * 47) % 251 - 125
        local units = (i * 13) % 31 + 1
        if (id in orders) {
            if (i % 5 == 0) {
                settled += orders[id]
                delete orders[id]
            } else {
                orders[id] = orders[id] + units
            }
        } else {
            orders[id] <- units
        }
    }
    for (local id = -125; id <= 125; ++id) {
        if (id in orders) settled += (id + 126) * orders[id]
    }
    return settled
}
