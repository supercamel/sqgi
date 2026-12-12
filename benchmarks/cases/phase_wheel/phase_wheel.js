class WheelVoice {
  constructor(k) {
    this.phase = 0;
    this.rate = 37 + 13 * k;
    this.shift = k & 3;
  }
  tickVoice(delta) {
    this.phase = (this.phase + this.rate + delta) & 65535;
    return (this.phase >> this.shift) & 255;
  }
}

function driveVoices(voices, n) {
  let mix = 0;
  for (let i = 0; i < n; ++i)
    mix = ((mix << 1) ^ voices[i % 7].tickVoice(i & 15)) & 0x3fffffff;
  return mix;
}

function phase_wheel_kernel(n) {
  const voices = [];
  for (let k = 0; k < 7; ++k) voices.push(new WheelVoice(k));
  let mix = driveVoices(voices, n);
  for (const voice of voices) mix += voice.phase;
  return mix;
}
