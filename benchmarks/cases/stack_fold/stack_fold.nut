// Accumulate variable-size blocks. A second name reads the stack as it grows.
// The rolling checksum depends on the order in which values are removed.
function stack_fold_kernel(n) {
    local stack = [], view = stack
    local total = 0
    for (local i = 0; i < n; ++i) {
        local value = ((i * 59) ^ (i >> 3)) & 1023
        stack.append(value)
        if ((value & 63) == 7 || view.len() >= 96) {
            while (view.len() > 0)
                total = (total * 31 + stack.pop()) & 0x3fffffff
        }
    }
    while (view.len() > 0)
        total = (total * 31 + stack.pop()) & 0x3fffffff
    return total
}
