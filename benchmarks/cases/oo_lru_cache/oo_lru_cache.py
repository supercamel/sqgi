class OoLruNode:
    def __init__(self, k, v):
        self.key = k
        self.val = v
        self.prev = None
        self.next = None


class OoLruCache:
    def __init__(self, cap):
        self.cap = cap
        self.count = 0
        self.head = None
        self.tail = None
        self.map = {}

    def unlink(self, node):
        if node.prev is not None:
            node.prev.next = node.next
        else:
            self.head = node.next
        if node.next is not None:
            node.next.prev = node.prev
        else:
            self.tail = node.prev
        node.prev = None
        node.next = None

    def push_front(self, node):
        node.prev = None
        node.next = self.head
        if self.head is not None:
            self.head.prev = node
        else:
            self.tail = node
        self.head = node

    def get(self, k):
        node = self.map.get(k)
        if node is None:
            return -1
        if node is not self.head:
            self.unlink(node)
            self.push_front(node)
        return node.val

    def put(self, k, v):
        existing = self.map.get(k)
        if existing is not None:
            existing.val = v
            if existing is not self.head:
                self.unlink(existing)
                self.push_front(existing)
            return
        if self.count == self.cap:
            victim = self.tail
            self.unlink(victim)
            del self.map[victim.key]
            self.count -= 1
        node = OoLruNode(k, v)
        self.push_front(node)
        self.map[k] = node
        self.count += 1


def oo_lru_cache_kernel(n):
    cache = OoLruCache(8)
    total = 0
    for i in range(n):
        k = (i * 5 + (i >> 3)) & 15
        v = cache.get(k)
        if v < 0:
            nv = (i * 13 + 7) & 1023
            cache.put(k, nv)
            total = (total + nv) & 0x3fffffff
        else:
            total = (total + v * 3) & 0x3fffffff
    return total
