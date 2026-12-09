def make_persist_handler(seed, mult):
    acc = seed
    def h(x):
        nonlocal acc
        acc = (acc * mult + x + 17) & 0x3fffffff
        return acc
    return h

class PersistEventBus:
    __slots__ = ("handlers",)
    def __init__(self):
        self.handlers = [
            make_persist_handler(3, 5),
            make_persist_handler(7, 3),
            make_persist_handler(11, 7),
            make_persist_handler(13, 9),
        ]
    def emit(self, ch, payload):
        return self.handlers[ch](payload)

def persist_event_bus_setup(): return PersistEventBus()
def persist_event_bus_step(bus, i):
    return bus.emit(i & 3, (i * 7 + 3) & 255)
