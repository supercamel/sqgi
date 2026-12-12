class DriftMonitor:
    def __init__(self):
        self.offset = None
        self.previous = self.variation = 0.0

    def observe_drift(self, raw):
        corrected = self.previous
        if self.offset is not None:
            corrected = raw - self.offset
        delta = corrected - self.previous
        self.previous = corrected
        self.variation += (delta * delta - self.variation) * 0.125
        return self.variation + corrected * 0.25


def drift_monitor_kernel(n):
    monitor, total = DriftMonitor(), 0.0
    for i in range(n):
        if (i & 31) == 0:
            monitor.offset = None if i & 64 else (i & 128) * 0.00390625
        total += monitor.observe_drift(((i * 19 & 127) - 64) * 0.03125)
    return total + monitor.previous
