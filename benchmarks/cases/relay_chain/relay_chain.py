class AddRelay:
    def __init__(self):
        self.state = 11

    def send(self, x):
        self.state = (self.state + x + 17) & 4095
        return self.state


class FoldRelay:
    def __init__(self):
        self.state = 5

    def send(self, x):
        self.state = ((self.state * 13) ^ x) & 4095
        return self.state


class RelayChain:
    def __init__(self, a, b):
        self.first, self.second = a, b

    def forward(self, x):
        return self.second.send(self.first.send(x))


def relay_chain_kernel(n):
    a, b = AddRelay(), FoldRelay()
    paths = [RelayChain(a, b), RelayChain(b, a), RelayChain(a, a), RelayChain(b, b)]
    total = 0
    for i in range(n):
        path = paths[((i * 7) ^ (i >> 4)) & 3]
        total += path.forward((i * 19 + 3) & 1023)
    return total + a.state * 7 + b.state * 11
