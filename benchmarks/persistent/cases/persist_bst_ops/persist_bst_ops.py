class PersistBstNode:
    __slots__ = ("key", "val", "left", "right")
    def __init__(self, k, v):
        self.key = k; self.val = v; self.left = None; self.right = None
    def insert(self, k, v):
        if k < self.key:
            if self.left is None: self.left = PersistBstNode(k, v)
            else: self.left.insert(k, v)
        elif k > self.key:
            if self.right is None: self.right = PersistBstNode(k, v)
            else: self.right.insert(k, v)
        else:
            self.val = v
    def find(self, k):
        cur = self
        while cur is not None:
            if k == cur.key: return cur.val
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

def persist_bst_ops_setup():
    root = PersistBstNode(31, 1)
    for i in range(31):
        root.insert((i * 19 + 7) & 63, i + 1)
    return root

def persist_bst_ops_step(root, i):
    q = (i * 11 + 3) & 63
    v = root.find(q)
    out = v if v >= 0 else 0
    if (i & 7) == 0:
        uk = ((i >> 3) * 19 + 7) & 63
        out = (out + root.add_val(uk, 3)) & 0x3fffffff
    return out
