function packet_queue_kernel(n) {
    // Replace one slot, then consume the old packet through its saved alias.
    local empty = { value = 0 }
    local queue = array(16, empty)
    local total = 0
    for (local i = 0; i < n; ++i) {
        local slot = i & 15
        local old = queue[slot]
        local packet = { value = (i * 37 + total) & 1023 }
        if ((packet.value & 3) == 1) packet.extra <- i & 31
        queue[slot] = packet
        local delta = ("extra" in old) ? old.extra : 0
        total = (total + old.value + delta) & 0x3fffffff
    }
    return total + queue[0].value
}
