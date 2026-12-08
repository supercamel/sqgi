import math

def math_intrinsic_kernel(n):
    total = 0.0
    for i in range(n):
        x = float((i % 97) + 1)
        total += math.sqrt(x) + math.sin(0.0) + math.cos(0.0)
        total += math.fabs(-3.5) + math.floor(1.75) + math.ceil(1.25)
        total += math.pow(1.0001, float(i % 5))
    return total
