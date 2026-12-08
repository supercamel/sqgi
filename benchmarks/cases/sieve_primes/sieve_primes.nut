function sieve_primes_kernel(n) {
    local flags = array(64, 0)
    local total = 0
    for (local i = 0; i < n; i++) {
        local limit = 48 + (i % 17)
        for (local k = 0; k < limit; k++) flags[k] = 1
        flags[0] = 0
        flags[1] = 0
        for (local p = 2; p * p < limit; p++) {
            if (flags[p]) {
                for (local m = p * p; m < limit; m += p) flags[m] = 0
            }
        }
        for (local k = 2; k < limit; k++) {
            if (flags[k]) total += k
        }
    }
    return total
}
