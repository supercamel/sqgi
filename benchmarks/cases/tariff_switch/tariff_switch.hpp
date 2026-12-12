#pragma once

BENCH_NOINLINE double tariff_switch(Int n) {
    struct Tariff {
        virtual double price(double units) const = 0;
    };
    struct Flat : Tariff {
        double price(double units) const override { return units * 0.25; }
    } flat;
    struct Tier : Tariff {
        double price(double units) const override {
            return units > 4.0 ? 1.0 + (units - 4.0) * 0.125 : units * 0.25;
        }
    } tier;
    struct Meter {
        const Tariff *tariff = nullptr;
        const double *discount = nullptr;
        double usage = 0, cost = 0;
        double chargeUsage(double units) {
            usage += units;
            double fee = tariff->price(units);
            if (discount) fee *= 1.0 - *discount;
            cost += fee;
            return fee;
        }
    } meter;
    const double rebate = 0.125;
    double total = 0;
    for (Int i = 0; i < n; ++i) {
        if ((i & 63) == 0) meter.tariff = (i & 64) ? static_cast<const Tariff *>(&tier) : &flat;
        if ((i & 127) == 0) meter.discount = (i & 128) ? &rebate : nullptr;
        total += meter.chargeUsage((i * 11 & 63) / 8.0) * ((i & 3) + 1);
    }
    return total + meter.usage + meter.cost;
}
