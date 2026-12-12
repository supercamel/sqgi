// Track requests per session, closing and later reusing identifiers.
// Two distinct tables share a key on every completed session.
function session_expiry_kernel(n) {
    local pending = {}, closed = {}
    local total = 0
    for (local i = 0; i < n; ++i) {
        local id = "client/" + ((i * 41 + (i >> 3)) & 255).tostring()
        if (id in pending) {
            if ((i & 3) == 0) {
                local hits = delete pending[id]
                closed[id] <- hits
                total = (total + 17 * hits) & 0x3fffffff
            } else {
                pending[id] = pending[id] + 1
            }
        } else {
            pending[id] <- 1
            if (id in closed) total = (total + closed[id]) & 0x3fffffff
        }
    }
    return total + 257 * pending.len() + closed.len()
}
