class OoRingQueue:
    def __init__(self, cap):
        self.buf = [0] * cap
        self.cap = cap
        self.mask = cap - 1
        self.head = 0
        self.tail = 0
        self.count = 0

    def is_empty(self):
        return self.count == 0

    def is_full(self):
        return self.count == self.cap

    def size(self):
        return self.count

    def push(self, v):
        if self.count == self.cap:
            return False
        self.buf[self.tail] = v
        self.tail = (self.tail + 1) & self.mask
        self.count = self.count + 1
        return True

    def peek(self):
        if self.count == 0:
            return -1
        return self.buf[self.head]

    def pop(self):
        if self.count == 0:
            return -1
        v = self.buf[self.head]
        self.head = (self.head + 1) & self.mask
        self.count = self.count - 1
        return v


def oo_ring_queue_kernel(n):
    qa = OoRingQueue(16)
    qb = OoRingQueue(16)
    total = 0
    for i in range(n):
        for k in range(4):
            qa.push((i * 13 + k * 7) & 4095)
        while (not qa.is_empty()) and (not qb.is_full()):
            v = qa.pop()
            qb.push((v * 3 + 5) & 4095)
        for k in range(3):
            if not qb.is_empty():
                total = (total + qb.peek() + qb.pop()) & 0x3fffffff
        total = (total + qa.size() + qb.size()) & 0x3fffffff
    return total
