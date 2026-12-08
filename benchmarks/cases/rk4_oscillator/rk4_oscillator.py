import math

def rk4_acc(x, v, t):
    return -4.0 * x - 0.15 * v + 0.5 * math.sin(1.5 * t)


def rk4_oscillator_kernel(n):
    x, v, t, dt, checksum = 1.0, 0.0, 0.0, 0.01, 0.0
    for _ in range(n):
        k1x = v
        k1v = rk4_acc(x, v, t)
        k2x = v + 0.5 * dt * k1v
        k2v = rk4_acc(x + 0.5 * dt * k1x, k2x, t + 0.5 * dt)
        k3x = v + 0.5 * dt * k2v
        k3v = rk4_acc(x + 0.5 * dt * k2x, k3x, t + 0.5 * dt)
        k4x = v + dt * k3v
        k4v = rk4_acc(x + dt * k3x, k4x, t + dt)
        x += (dt / 6.0) * (k1x + 2.0 * k2x + 2.0 * k3x + k4x)
        v += (dt / 6.0) * (k1v + 2.0 * k2v + 2.0 * k3v + k4v)
        t += dt
        checksum += x * 0.25 + v * 0.125
    return checksum + x * 3.0 + v * 5.0
