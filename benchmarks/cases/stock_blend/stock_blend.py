class StockLine:
    def __init__(self, k):
        self.units = k + 9
        self.cost = 1.0 + 0.125 * k

    def receive(self, count, price):
        value = self.cost * self.units + price * count
        self.units += count
        self.cost = value / self.units

    def sell(self, count, price):
        if self.units < count:
            self.receive(count + 9, price)
        self.units -= count
        return self.cost * count


def value_sales(lines, n):
    total = 0.0
    for i in range(n):
        k = (i * 7 + (i >> 3)) & 31
        price = 0.5 + ((i * 13) & 63) * 0.03125
        total += lines[k].sell(1 + ((i >> 2) & 7), price)
    return total


def stock_blend_kernel(n):
    lines = [StockLine(k) for k in range(32)]
    lines[27] = lines[5]
    total = value_sales(lines, n)
    for k, line in enumerate(lines):
        total += (k + 1) * line.units * line.cost
    return total
