class Sample:
    def __init__(self, x, y, pressure):
        self.x, self.y, self.pressure = x, y, pressure

    def smooth(self, x, y, p):
        return Sample(self.x + (x - self.x) * 0.25, self.y + (y - self.y) * 0.25,
                      self.pressure + (p - self.pressure) * 0.5)


class Stroke:
    def __init__(self):
        self.last = Sample(0.0, 0.0, 0.0)

    def sample_brush(self, x, y, p):
        prev = self.last
        self.last = prev.smooth(x, y, p)
        return {'start': prev, 'finish': self.last}


def brush_history_kernel(n):
    brush = Stroke()
    history = [brush.last] * 8
    total = 0.0
    for i in range(n):
        segment = brush.sample_brush((i & 63) / 4, (i * 7 & 127) / 8, (i & 15) / 16)
        old = history[i & 7]
        history[i & 7] = segment['finish']
        total += (segment['finish'].x - old.x) * segment['start'].pressure + old.y * segment['finish'].pressure
    return total
