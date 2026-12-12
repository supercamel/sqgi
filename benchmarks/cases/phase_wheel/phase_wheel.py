class WheelVoice:
    def __init__(self, k):
        self.phase = 0
        self.rate = 37 + 13 * k
        self.shift = k & 3

    def tick_voice(self, delta):
        self.phase = (self.phase + self.rate + delta) & 65535
        return (self.phase >> self.shift) & 255


def drive_voices(voices, n):
    mix = 0
    for i in range(n):
        mix = ((mix << 1) ^ voices[i % 7].tick_voice(i & 15)) & 0x3fffffff
    return mix


def phase_wheel_kernel(n):
    voices = [WheelVoice(k) for k in range(7)]
    mix = drive_voices(voices, n)
    return mix + sum(v.phase for v in voices)
