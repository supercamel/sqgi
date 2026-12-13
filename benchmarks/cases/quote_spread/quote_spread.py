class PriceQuote:
    def __init__(self, b, a):
        self.bid, self.ask = b, a

    def merge(self, other):
        b = self.bid if self.bid > other.bid else other.bid
        a = self.ask if self.ask < other.ask else other.ask
        return PriceQuote(b, a)


def quote_spread_kernel(n):
    total = 0.0
    for i in range(n):
        x = ((i * 13) & 63) * 0.03125
        y = ((i * 47) & 127) * 0.015625
        first = PriceQuote(x, x + 0.5)
        second = PriceQuote(y, y + 0.25)
        best = first.merge(second)
        total += best.ask - best.bid
    return total
