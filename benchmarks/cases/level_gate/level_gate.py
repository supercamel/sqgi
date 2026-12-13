class LevelGate:
    def __init__(self):
        self.gain, self.held = 0.0, 0

    def filter(self, x):
        if x >= 0.875:
            self.gain, self.held = 1.0, 3
        elif self.held > 0:
            self.held -= 1
        else:
            self.gain *= 0.75
        return x * self.gain + self.held * 0.0625


def level_gate_kernel(n):
    channels = [LevelGate() for _ in range(4)]
    total = 0.0
    for i in range(n):
        x = ((i * 37) & 255) * 0.00390625
        total += channels[(i ^ (i >> 4)) & 3].filter(x)
    return total + channels[0].gain + channels[2].held
