#pragma once

namespace phase_wheel_workload {
struct Voice {
    Int phase = 0, rate = 0, shift = 0;
    Int tick_voice(Int delta) {
        phase = (phase + rate + delta) & 65535;
        return (phase >> shift) & 255;
    }
};
using Voices = std::array<Voice, 7>;

inline Int drive_voices(Voices &voices, Int n) {
    Int mix = 0;
    for (Int i = 0; i < n; ++i)
        mix = ((mix << 1) ^ voices[i % 7].tick_voice(i & 15)) & 0x3fffffff;
    return mix;
}
}

BENCH_NOINLINE Int phase_wheel(Int n) {
    using namespace phase_wheel_workload;
    Voices voices{};
    for (Int k = 0; k < 7; ++k) {
        voices[k].rate = 37 + 13 * k;
        voices[k].shift = k & 3;
    }
    Int mix = drive_voices(voices, n);
    for (const auto &voice : voices) mix += voice.phase;
    return mix;
}
