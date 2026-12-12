// One linked stereo compressor. Intermediate pairs stay inside the call tree.
class StereoPair {
    left = 0.0
    right = 0.0
    constructor(l, r) { this.left = l; this.right = r }
    function _add(b) { return StereoPair(this.left + b.left, this.right + b.right) }
    function _mul(g) { return StereoPair(this.left * g, this.right * g) }
    function power() { return (this.left * this.left + this.right * this.right) * 0.5 }
}

class StereoCompressor {
    envelope = 0.0
    function compress(pair, blend = 0.75) {
        local level = sqrt(pair.power())
        this.envelope += (level - this.envelope) * (level > this.envelope ? 0.25 : 0.03125)
        local wet = pair * (1.0 / (1.0 + this.envelope))
        return wet * blend + pair * (1.0 - blend)
    }
    function renderStereo(l, r) {
        local output = this.compress(StereoPair(l, r))
        return output.left + output.right * 0.5 + this.envelope
    }
}

function stereo_dynamics_kernel(n) {
    local effect = StereoCompressor()
    local total = 0.0
    for (local i = 0; i < n; ++i) {
        local l = ((i * 13 & 127) - 64) * 0.015625
        local r = ((i * 29 & 255) - 128) * 0.0078125
        total += effect.renderStereo(l, r)
    }
    return total
}
