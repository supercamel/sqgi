function timer_heap_kernel(n) {
    // Reschedule the next deadline. The low seven bits break ties by timer ID.
    local heap = []
    for (local j = 0; j < 128; j++) heap.append(j)
    local sum = 0
    for (local i = 0; i < n; i++) {
        local first = heap[0]
        local id = first & 127
        local due = first + (1 + ((id * 11 + i) & 63)) * 128
        local p = 0
        while (2 * p + 1 < 128) {
            local child = 2 * p + 1
            if (child + 1 < 128 && heap[child+1] < heap[child]) child++
            if (due <= heap[child]) break
            heap[p] = heap[child]
            p = child
        }
        heap[p] = due
        sum = (sum + first) & 0x3fffffff
    }
    return sum
}
