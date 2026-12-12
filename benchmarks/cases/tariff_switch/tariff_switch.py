class FlatTariff:
    def price(self, units):
        return units * 0.25


class TierTariff:
    def price(self, units):
        return 1.0 + (units - 4.0) * 0.125 if units > 4.0 else units * 0.25


class Meter:
    def __init__(self):
        self.tariff = self.discount = None
        self.usage = self.cost = 0.0

    def charge_usage(self, units):
        self.usage += units
        fee = self.tariff.price(units)
        if self.discount is not None:
            fee *= 1.0 - self.discount
        self.cost += fee
        return fee


def tariff_switch_kernel(n):
    meter = Meter()
    flat, tier = FlatTariff(), TierTariff()
    total = 0.0
    for i in range(n):
        if (i & 63) == 0:
            meter.tariff = tier if i & 64 else flat
        if (i & 127) == 0:
            meter.discount = 0.125 if i & 128 else None
        total += meter.charge_usage((i * 11 & 63) / 8) * ((i & 3) + 1)
    return total + meter.usage + meter.cost
