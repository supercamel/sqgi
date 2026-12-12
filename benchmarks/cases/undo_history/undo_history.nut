function undo_history_kernel(n) {
    // Keep a bounded chain of edits, undoing some and discarding a page at a time.
    local head = null
    local sum = 0
    for (local i = 0; i < n; i++) {
        if ((i & 127) == 0) head = null
        if (head != null && (i & 7) >= 6) {
            head = head.prev
        } else {
            local old = head == null ? 0 : head.value
            head = {value = (old * 13 + i) & 65535, prev = head}
        }
        if (head != null) sum = (sum + head.value) & 0x3fffffff
    }
    return sum
}
