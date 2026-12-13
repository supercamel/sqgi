// Independent channels hold a gain for a few samples before it fades.
class LevelGate {
    gain = 0.0
    held = 0
    function filter(x) {
        if (x >= 0.875) {
            this.gain = 1.0
            this.held = 3
        } else if (this.held > 0) {
            this.held -= 1
        } else {
            this.gain *= 0.75
        }
        return x * this.gain + this.held * 0.0625
    }
}
function level_gate_kernel(n) {
    local channels = [LevelGate(), LevelGate(), LevelGate(), LevelGate()]
    local sum = 0.0
    for (local i = 0; i < n; ++i) {
        local x = ((i * 37) & 255) * 0.00390625
        sum += channels[(i ^ (i >> 4)) & 3].filter(x)
    }
    return sum + channels[0].gain + channels[2].held
}
