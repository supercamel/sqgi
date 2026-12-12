function mixed_samples_kernel(n) {
  const readings = new Array(64).fill(0);
  let sum = 0;
  for (let i = 0; i < n; i++) {
    const raw = (i * 37 + 3) & 255;
    let sample = raw;
    if (raw < 13) sample = null;
    else if (raw < 85) sample = raw * 0.125;
    readings[i & 63] = sample;
    const prev = readings[(i + 17) & 63];
    if (prev !== null && sample !== null) sum += (prev + sample) * 0.5;
  }
  return sum;
}
