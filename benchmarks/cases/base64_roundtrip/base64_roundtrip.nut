function base64_roundtrip_kernel(n) {
    local enc_tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"
    local dec_tbl = array(128, 0)
    for (local k = 0; k < 64; k++) dec_tbl[enc_tbl[k]] = k
    local src = array(24, 0)
    local enc = array(32, 0)
    local dec = array(24, 0)
    local total = 0
    for (local i = 0; i < n; i++) {
        for (local k = 0; k < 24; k++) src[k] = (i * 13 + k * 7 + 33) & 127
        local oi = 0
        for (local k = 0; k < 24; k += 3) {
            local v = (src[k] << 16) | (src[k + 1] << 8) | src[k + 2]
            enc[oi++] = enc_tbl[(v >> 18) & 63]
            enc[oi++] = enc_tbl[(v >> 12) & 63]
            enc[oi++] = enc_tbl[(v >> 6) & 63]
            enc[oi++] = enc_tbl[v & 63]
        }
        local di = 0
        for (local k = 0; k < 32; k += 4) {
            local v = (dec_tbl[enc[k]] << 18) | (dec_tbl[enc[k + 1]] << 12) | (dec_tbl[enc[k + 2]] << 6) | dec_tbl[enc[k + 3]]
            dec[di++] = (v >> 16) & 255
            dec[di++] = (v >> 8) & 255
            dec[di++] = v & 255
        }
        total += dec[0] + dec[11] + dec[23] + enc[0] + enc[31]
    }
    return total
}
