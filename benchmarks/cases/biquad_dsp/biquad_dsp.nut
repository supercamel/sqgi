function biquad_dsp_kernel(n) {
    local z1a = 0.0, z2a = 0.0, z1b = 0.0, z2b = 0.0
    local energy = 0.0
    for (local i = 0; i < n; i++) {
        for (local s = 0; s < 16; s++) {
            local x = ((i + s) % 13) * 0.1 - 0.6
            local y1 = 0.0674552738890719 * x + z1a
            z1a = 0.1349105477781438 * x - (-1.1429805025399011) * y1 + z2a
            z2a = 0.0674552738890719 * x - 0.41280159809618877 * y1
            local y2 = 0.2928932188134525 * y1 + z1b
            z1b = -(-0.585786437626905) * y2 + z2b
            z2b = -0.2928932188134525 * y1 - 0.4142135623730951 * y2
            energy += y2 * y2
        }
    }
    return energy + z1a + z2b
}
