function string_case_ascii_kernel(n) {
    local samples = [
        "HelloWorld_JIT_2026",
        "SquirrelBytecodeLLVM",
        "MixedCase_String_Bench",
        "QuickBrownFox12345"
    ]
    local total = 0
    for (local i = 0; i < n; i++) {
        local s = samples[i & 3]
        local lo = s.tolower()
        local hi = lo.toupper()
        local len = hi.len()
        total += lo[0] + hi[0] + lo[len - 1] + hi[len - 1] + (lo == hi ? 1 : 0)
    }
    return total
}
