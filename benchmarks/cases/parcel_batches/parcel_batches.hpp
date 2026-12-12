#pragma once

BENCH_NOINLINE double parcel_batches(Int n) {
    struct Wrap {
        virtual double packed(double mass) const = 0;
    };
    struct Plain : Wrap {
        double packed(double mass) const override { return mass + 0.125; }
    } plain;
    struct Padded : Wrap {
        double packed(double mass) const override { return mass * 1.125 + 0.25; }
    } padded;
    struct Batch {
        double weight, count;
        double score() const { return weight + count * 0.5; }
    };
    struct Line {
        const Wrap *wrap = nullptr;
        Batch last{};
        double weight = 0, count = 0;
        double packBatch(double mass) {
            count += 1;
            weight += wrap->packed(mass);
            Batch batch{weight, count};
            if (batch.weight >= 16) {
                last = batch;
                weight = count = 0;
            }
            return batch.score() + last.score() * 0.125;
        }
    } line;
    double total = 0;
    for (Int i = 0; i < n; ++i) {
        if ((i & 63) == 0) line.wrap = (i & 64) ? static_cast<const Wrap *>(&padded) : &plain;
        total += line.packBatch(0.25 + (i * 17 & 63) / 16.0);
    }
    return total + line.weight + line.count;
}
