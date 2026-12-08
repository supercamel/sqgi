function lu_solve_4x4_kernel(n) {
  const m = new Array(16).fill(0.0);
  const b = new Array(4).fill(0.0);
  const x = new Array(4).fill(0.0);
  let total = 0.0;
  for (let iter = 0; iter < n; iter++) {
    const shift = (iter % 11) * 0.05;
    for (let r = 0; r < 4; r++) {
      for (let c = 0; c < 4; c++) {
        let val = (((r + 1) * (c + 2)) % 7) * 0.1 + shift;
        if (r === c) val += 4.0;
        m[r * 4 + c] = val;
      }
      b[r] = (r + 1) + shift;
    }
    for (let k = 0; k < 4; k++) {
      const piv = m[k * 4 + k];
      for (let r = k + 1; r < 4; r++) {
        const factor = m[r * 4 + k] / piv;
        for (let c = k + 1; c < 4; c++) {
          m[r * 4 + c] -= factor * m[k * 4 + c];
        }
        b[r] -= factor * b[k];
      }
    }
    for (let r = 3; r >= 0; r--) {
      let s = b[r];
      for (let c = r + 1; c < 4; c++) s -= m[r * 4 + c] * x[c];
      x[r] = s / m[r * 4 + r];
    }
    total += x[0] + x[1] * 2.0 + x[2] * 3.0 + x[3] * 4.0;
  }
  return total;
}
