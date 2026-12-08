class PayloadBox:
    __slots__ = ('payload', 'label')

    def __init__(self, payload, label):
        self.payload = payload
        self.label = label

    def swap_with(self, other, label):
        previous = self.payload
        self.payload = other.payload
        self.label = label
        other.payload = previous
        return self.payload[0] + other.payload[1]


def dynamic_member_kernel(n):
    keys = ['x', 'y', 'z']
    state = dict(x=3, y=5, z=7, active=None, label='init')
    boxes = [PayloadBox([1, 2, 3], 'a'), PayloadBox([4, 5, 6], 'b')]
    total = 0
    for i in range(n):
        key = keys[i % 3]
        old = state[key]
        state[key] = old + (i % 17)
        state['active'] = boxes[i % 2]
        state['label'] = key
        box = state['active']
        total = (total + box.swap_with(boxes[(i + 1) % 2], key)) % 1000003
        box.payload[i % 3] = (box.payload[i % 3] + state[key] + i) % 997
        total = (total + box.payload[(i + 2) % 3] + state[key]) % 1000003
    return total + state['x'] * 3 + state['y'] * 5 + state['z'] * 7 + boxes[0].payload[0] * 11 + boxes[1].payload[2] * 13
