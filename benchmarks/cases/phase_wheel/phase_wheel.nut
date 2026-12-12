// Seven independent oscillators use different rates and quantization shifts.
class WheelVoice {
    phase = 0
    rate = 0
    shift = 0
    constructor(k) { this.rate = 37 + 13 * k; this.shift = k & 3 }
    function tickVoice(delta) {
        this.phase = (this.phase + this.rate + delta) & 65535
        return (this.phase >> this.shift) & 255
    }
}

function drive_voices(voices, n) {
    local mix = 0
    for (local i = 0; i < n; ++i)
        mix = ((mix << 1) ^ voices[i % 7].tickVoice(i & 15)) & 0x3fffffff
    return mix
}

function phase_wheel_kernel(n) {
    local voices = []
    for (local k = 0; k < 7; ++k) voices.append(WheelVoice(k))
    local mix = drive_voices(voices, n)
    foreach (voice in voices) mix += voice.phase
    return mix
}
