function rk4_acc(x, v, t) {
    return -4.0 * x - 0.15 * v + 0.5 * sin(1.5 * t)
}

function rk4_oscillator_kernel(n) {
    local x = 1.0, v = 0.0, t = 0.0, dt = 0.01, checksum = 0.0
    for (local i = 0; i < n; i++) {
        local k1x = v
        local k1v = rk4_acc(x, v, t)
        local k2x = v + 0.5 * dt * k1v
        local k2v = rk4_acc(x + 0.5 * dt * k1x, k2x, t + 0.5 * dt)
        local k3x = v + 0.5 * dt * k2v
        local k3v = rk4_acc(x + 0.5 * dt * k2x, k3x, t + 0.5 * dt)
        local k4x = v + dt * k3v
        local k4v = rk4_acc(x + dt * k3x, k4x, t + dt)
        x += (dt / 6.0) * (k1x + 2.0 * k2x + 2.0 * k3x + k4x)
        v += (dt / 6.0) * (k1v + 2.0 * k2v + 2.0 * k3v + k4v)
        t += dt
        checksum += x * 0.25 + v * 0.125
    }
    return checksum + x * 3.0 + v * 5.0
}
