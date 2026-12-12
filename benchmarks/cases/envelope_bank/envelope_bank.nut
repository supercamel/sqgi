// Smooth each channel with faster attack than release. A frame updates a
// rotating subset of the channels, weighted by a separate gain curve.
class Envelope {
    level = 0.0
    function sample(x) {
        if (x < 0.0) x = -x
        local rate = x > this.level ? 0.5 : 0.0625
        this.level = this.level + (x - this.level) * rate
        return this.level
    }
}

class EnvelopeBank {
    channels = null
    gains = null
    constructor() {
        this.channels = []
        this.gains = []
        for (local k = 0; k < 16; ++k) {
            this.channels.append(Envelope())
            this.gains.append(0.25 + (k & 7) * 0.0625)
        }
    }
    function frame(i) {
        local peak = 0.0
        for (local j = 0; j < 3; ++j) {
            local k = (i + j * 5) & 15
            local x = (((i * 97 + j * 29) & 1023) - 512) * 0.001953125
            local y = this.channels[k].sample(x) * this.gains[k]
            if (y > peak) peak = y
        }
        return peak
    }
}

function monitor_levels(bank, n) {
    local total = 0.0
    for (local i = 0; i < n; ++i) total += bank.frame(i)
    return total
}

function envelope_bank_kernel(n) {
    local bank = EnvelopeBank()
    local total = monitor_levels(bank, n)
    foreach (k, channel in bank.channels) total += (k + 1) * channel.level
    return total
}
