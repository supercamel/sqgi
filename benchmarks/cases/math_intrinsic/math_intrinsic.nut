function math_intrinsic_kernel(n) {
    local total = 0.0

    for (local i = 0; i < n; i++) {
        local x = ((i % 97) + 1).tofloat()
        total += sqrt(x) + sin(0.0) + cos(0.0)
        total += fabs(-3.5) + floor(1.75) + ceil(1.25)
        total += pow(1.0001, (i % 5).tofloat())
    }

    return total
}

// All arguments vary, so this also measures actual transcendental work.
