function rotor_mix_kernel(n) {
  let total = 0.0;
  for (let i = 0; i < n; ++i) {
    const angle = ((i * 53 & 4095) - 2048) * 0.001;
    const left = (i & 31) * 0.125;
    const right = (i & 15) * 0.25;
    total += left * Math.cos(angle) - right * Math.sin(angle);
  }
  return total;
}
