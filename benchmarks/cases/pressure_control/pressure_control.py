class Regulator:
    def __init__(self):
        self.position = 0.0

    def adjust(self, target):
        step = 0.375 if target > self.position else -0.25
        self.position += step
        return target - self.position


def pressure_control_kernel(n):
    controller = Regulator()
    total = 0.0
    for i in range(n):
        target = (((i * 47) ^ (i >> 4)) & 255) * 0.125
        total += controller.adjust(target)
    return total + controller.position * 3.0
