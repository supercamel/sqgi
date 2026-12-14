// Alternate between valid names and failures at different byte positions.
function header_tokens_kernel(n) {
    local allowed = array(127, true)
    allowed[58] = false
    local accepts = function(s) {
        foreach (c in s) if (c < 33 || c > 126 || !allowed[c]) return false
        return true
    }
    local names = ["Accept", "Host", "Bad Name", "Cache-Control", "X:Id", "\tA", "Date\0X", "X-Test"]
    local total = 0
    for (local i = 0; i < n; ++i) {
        if ((i & 31) == 0) allowed[45] = !allowed[45]
        local name = names[(i * 5) & 7]
        total = (total * 33 + (accepts(name) ? name.len() : 17) + (i & 3)) & 65535
    }
    return total
}
