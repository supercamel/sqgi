class Till:
    def __init__(self, k):
        self.cash = k * 11 + 50

    def post(self, amount):
        self.cash += amount


def till_pairs_kernel(n):
    tills = [Till(k) for k in range(16)]
    tills[9] = tills[3]
    total = 0
    for i in range(n):
        a, b = tills[(i * 5) & 15], tills[(i >> 3) & 15]
        amount = (i & 7) + 1
        a.post(-amount)
        b.post(amount)
        total = (total + a.cash * 3 + b.cash) & 0x3fffffff
    return total + sum((k + 1) * till.cash for k, till in enumerate(tills))
