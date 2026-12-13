class SensorGate {
    limit = 0
    reset = -9
    function sample(value) {
        if (value >= this.limit) return value
        return this.reset
    }
}

function filter_sensor(gate, n) {
    local sum = 0
    for (local i = 0; i < n; ++i) {
        local x = ((i * 13) & 127) - 64
        local y = gate.sample(x)
        gate.limit = ((y * 3 + i) & 63) - 32
        sum = (sum + y) & 0x3fffffff
    }
    return sum
}

function sensor_gate_kernel(n) {
    return filter_sensor(SensorGate(), n)
}
