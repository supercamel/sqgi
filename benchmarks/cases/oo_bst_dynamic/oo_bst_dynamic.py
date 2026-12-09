class OoBstNode:
    def __init__(self, k, v):
        self.key = k
        self.val = v
        self.left = None
        self.right = None

    def insert(self, k, v):
        if k < self.key:
            if self.left is None:
                self.left = OoBstNode(k, v)
            else:
                self.left.insert(k, v)
        elif k > self.key:
            if self.right is None:
                self.right = OoBstNode(k, v)
            else:
                self.right.insert(k, v)
        else:
            self.val = v

    def find(self, k):
        cur = self
        while cur is not None:
            if k == cur.key:
                return cur.val
            cur = cur.left if k < cur.key else cur.right
        return -1

    def add_val(self, k, delta):
        cur = self
        while cur is not None:
            if k == cur.key:
                cur.val = (cur.val + delta) & 0x3fffffff
                return cur.val
            cur = cur.left if k < cur.key else cur.right
        return 0


def oo_bst_dynamic_kernel(n):
    root = OoBstNode(31, 1)
    for i in range(31):
        k = (i * 19 + 7) & 63
        root.insert(k, i + 1)
    total = 0
    for i in range(n):
        q = (i * 11 + 3) & 63
        v = root.find(q)
        if v >= 0:
            total = (total + v) & 0x3fffffff
        if (i & 7) == 0:
            uk = ((i >> 3) * 19 + 7) & 63
            total = (total + root.add_val(uk, 3)) & 0x3fffffff
    return total
