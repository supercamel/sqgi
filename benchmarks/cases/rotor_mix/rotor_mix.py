import math


def rotor_mix_kernel(n):
    total = 0.0
    for i in range(n):
        angle = ((i * 53 & 4095) - 2048) * 0.001
        left = (i & 31) * 0.125
        right = (i & 15) * 0.25
        total += left * math.cos(angle) - right * math.sin(angle)
    return total
