function base64_roundtrip_kernel(n) {
  const enc_tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  const dec_tbl = new Array(128).fill(0);
  for (let k = 0; k < 64; k++) dec_tbl[enc_tbl.charCodeAt(k)] = k;
  const src = new Array(24).fill(0);
  const enc = new Array(32).fill(0);
  const dec = new Array(24).fill(0);
  let total = 0;
  for (let i = 0; i < n; i++) {
    for (let k = 0; k < 24; k++) src[k] = (i * 13 + k * 7 + 33) & 127;
    let oi = 0;
    for (let k = 0; k < 24; k += 3) {
      const v = (src[k] << 16) | (src[k + 1] << 8) | src[k + 2];
      enc[oi++] = enc_tbl.charCodeAt((v >> 18) & 63);
      enc[oi++] = enc_tbl.charCodeAt((v >> 12) & 63);
      enc[oi++] = enc_tbl.charCodeAt((v >> 6) & 63);
      enc[oi++] = enc_tbl.charCodeAt(v & 63);
    }
    let di = 0;
    for (let k = 0; k < 32; k += 4) {
      const v = (dec_tbl[enc[k]] << 18) | (dec_tbl[enc[k + 1]] << 12) | (dec_tbl[enc[k + 2]] << 6) | dec_tbl[enc[k + 3]];
      dec[di++] = (v >> 16) & 255;
      dec[di++] = (v >> 8) & 255;
      dec[di++] = v & 255;
    }
    total += dec[0] + dec[11] + dec[23] + enc[0] + enc[31];
  }
  return total;
}
