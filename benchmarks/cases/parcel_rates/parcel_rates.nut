class ParcelTariff {
    light = 17
    standard = 73
    function fee(weight) {
        if (weight <= this.light) return 3
        if (weight <= this.standard) return 8
        return 19
    }
}
class ParcelAccount {
    tariff = null
    balance = 0
    constructor(prices) { this.tariff = prices }
    function charge(weight) {
        this.balance = (this.balance + this.tariff.fee(weight)) & 65535
    }
}

function scan_parcels(account, n) {
    local sum = 0
    for (local i = 0; i < n; ++i) {
        account.charge((i * 37) & 127)
        sum = (sum + account.balance) & 0x3fffffff
    }
    return sum
}

function parcel_rates_kernel(n) {
    local prices = ParcelTariff()
    local account = ParcelAccount(prices)
    local half = n >> 1
    local first = scan_parcels(account, half)
    prices.light = 32
    prices.standard = 65
    return (first + scan_parcels(account, n - half)) & 0x3fffffff
}
