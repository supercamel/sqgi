class ParcelTariff:
    def __init__(self):
        self.light = 17
        self.standard = 73

    def fee(self, weight):
        if weight <= self.light:
            return 3
        if weight <= self.standard:
            return 8
        return 19


class ParcelAccount:
    def __init__(self, prices):
        self.tariff = prices
        self.balance = 0

    def charge(self, weight):
        self.balance = (self.balance + self.tariff.fee(weight)) & 65535


def scan_parcels(account, n):
    total = 0
    for i in range(n):
        account.charge((i * 37) & 127)
        total = (total + account.balance) & 0x3fffffff
    return total


def parcel_rates_kernel(n):
    prices = ParcelTariff()
    account = ParcelAccount(prices)
    half = n >> 1
    first = scan_parcels(account, half)
    prices.light = 32
    prices.standard = 65
    return (first + scan_parcels(account, n - half)) & 0x3fffffff
