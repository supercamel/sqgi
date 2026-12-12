// Removing a calibration freezes the last observation. Zero is a valid offset.
class DriftMonitor {
    offset = null
    previous = 0.0
    variation = 0.0
    function observeDrift(raw) {
        local corrected = this.previous
        if (this.offset != null) corrected = raw - this.offset
        local delta = corrected - this.previous
        this.previous = corrected
        this.variation += (delta * delta - this.variation) * 0.125
        return this.variation + corrected * 0.25
    }
}

function drift_monitor_kernel(n) {
    local monitor = DriftMonitor(), total = 0.0
    for (local i = 0; i < n; ++i) {
        if ((i & 31) == 0) monitor.offset = (i & 64) ? null : (i & 128) * 0.00390625
        total += monitor.observeDrift(((i * 19 & 127) - 64) * 0.03125)
    }
    return total + monitor.previous
}
