import math

def math_variable_kernel(n):
    total = 0.0
    for i in range(n):
        x = float((i % 97) + 1) * 0.01
        total += math.sqrt(x) + math.sin(x) + math.cos(x) + math.log(x) + math.atan2(x, 0.75) + math.pow(x, 1.125)
    return total
