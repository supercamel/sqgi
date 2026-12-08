inline Int base64_roundtrip(Int n) {
    static constexpr const char *enc_tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    Int dec_tbl[128] = {};
    for (Int k = 0; k < 64; k++) dec_tbl[static_cast<unsigned char>(enc_tbl[k])] = k;
    Int src[24], enc[32], dec[24];
    Int total = 0;
    for (Int i = 0; i < n; i++) {
        for (Int k = 0; k < 24; k++) src[k] = (i * 13 + k * 7 + 33) & 127;
        Int oi = 0;
        for (Int k = 0; k < 24; k += 3) {
            Int v = (src[k] << 16) | (src[k + 1] << 8) | src[k + 2];
            enc[oi++] = static_cast<unsigned char>(enc_tbl[(v >> 18) & 63]);
            enc[oi++] = static_cast<unsigned char>(enc_tbl[(v >> 12) & 63]);
            enc[oi++] = static_cast<unsigned char>(enc_tbl[(v >> 6) & 63]);
            enc[oi++] = static_cast<unsigned char>(enc_tbl[v & 63]);
        }
        Int di = 0;
        for (Int k = 0; k < 32; k += 4) {
            Int v = (dec_tbl[enc[k]] << 18) | (dec_tbl[enc[k + 1]] << 12) | (dec_tbl[enc[k + 2]] << 6) | dec_tbl[enc[k + 3]];
            dec[di++] = (v >> 16) & 255;
            dec[di++] = (v >> 8) & 255;
            dec[di++] = v & 255;
        }
        total += dec[0] + dec[11] + dec[23] + enc[0] + enc[31];
    }
    return total;
}
