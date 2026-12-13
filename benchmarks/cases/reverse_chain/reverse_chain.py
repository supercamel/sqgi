class ChainItem:
    def __init__(self, k, rest):
        self.id = k
        self.next = rest


class ChainCursor:
    def __init__(self):
        self.pending = self.done = None
        for k in range(19, 0, -1):
            self.pending = ChainItem(k, self.pending)

    def advance(self):
        item = self.pending
        self.pending = item.next
        item.next = self.done
        self.done = item
        if self.pending is None:
            self.pending = self.done
            self.done = None
        return item.id


def reverse_steps(cursor, n):
    score = 0
    for i in range(n):
        score = (score + cursor.advance() * (1 + (i & 31))) & 0x3fffffff
    return score


def reverse_chain_kernel(n):
    cursor = ChainCursor()
    score = reverse_steps(cursor, n)
    item = cursor.pending
    for k in range(1, 20):
        if k == 20 - (n % 19):
            if item is not None:
                raise ValueError("pending length")
            item = cursor.done
        score += item.id * k
        item = item.next
    if item is not None:
        raise ValueError("chain length")
    return score
