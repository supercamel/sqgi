function tak_rec(x, y, z) {
    if (y >= x) return z
    return tak_rec(tak_rec(x - 1, y, z), tak_rec(y - 1, z, x), tak_rec(z - 1, x, y))
}

function recursive_tak_kernel(n) {
    local total = 0
    for (local i = 0; i < n; i++) {
        total += tak_rec(6 + (i % 3), 3, 0)
    }
    return total
}
