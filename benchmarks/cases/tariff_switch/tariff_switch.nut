// Change policy at a hot call site. A guard miss must charge the usage once.
class FlatTariff {
    function price(units) { return units * 0.25 }
}
class TierTariff {
    function price(units) {
        if (units > 4.0) return 1.0 + (units - 4.0) * 0.125
        return units * 0.25
    }
}
class UsageMeter {
    tariff = null
    discount = null
    usage = 0.0
    cost = 0.0
    function chargeUsage(units) {
        this.usage += units
        local fee = this.tariff.price(units)
        if (this.discount != null) fee *= 1.0 - this.discount
        this.cost += fee
        return fee
    }
}

function tariff_switch_kernel(n) {
    local meter = UsageMeter()
    local flat = FlatTariff(), tier = TierTariff()
    local total = 0.0
    for (local i = 0; i < n; ++i) {
        if ((i & 63) == 0) meter.tariff = (i & 64) ? tier : flat
        if ((i & 127) == 0) meter.discount = (i & 128) ? 0.125 : null
        total += meter.chargeUsage((i * 11 & 63) * 0.125) * ((i & 3) + 1)
    }
    return total + meter.usage + meter.cost
}
