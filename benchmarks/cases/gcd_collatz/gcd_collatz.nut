function gcd_collatz_kernel(n) {
    local total = 0
    for (local i = 0; i < n; i++) {
        local a = 1000 + i * 7
        local b = 357 + (i % 97) * 13
        while (b != 0) {
            local t = a % b
            a = b
            b = t
        }
        local x = 1 + (i % 127) + (a % 16)
        local steps = 0
        while (x > 1) {
            if ((x % 2) == 0) x = x / 2
            else x = x * 3 + 1
            steps++
        }
        total += a + steps
    }
    return total
}
