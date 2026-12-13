class SensorGate:
    def __init__(self):
        self.limit = 0
        self.reset = -9

    def sample(self, value):
        if value >= self.limit:
            return value
        return self.reset


def filter_sensor(gate, n):
    total = 0
    for i in range(n):
        x = ((i * 13) & 127) - 64
        y = gate.sample(x)
        gate.limit = ((y * 3 + i) & 63) - 32
        total = (total + y) & 0x3fffffff
    return total


def sensor_gate_kernel(n):
    return filter_sensor(SensorGate(), n)
