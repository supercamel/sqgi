// Carry word state across both backedges. Zero trips must preserve the seed.
function accumulate_words(seed, count) {
    local word = seed, result = 0
    for (local i = 0; i < count; ++i) {
        for (local j = 0; j < (i & 7); ++j) {
            word = (word << 3) ^ (word >>> 5) ^ (i + j)
            if (word & 1) result += word & 65535
            else result -= (word >> 7) & 255
        }
    }
    return result ^ word
}

// A zero divisor after successful calls must replay the original exception.
function signed_steps(n, divisor) {
    local sum = 0
    for (local i = 0; i < n; ++i) {
        local v = (i & 1) ? -i : i
        // Both polarities of integer truth, including a negative input.
        local invert = (i & 3) ? 0 : 1
        local direct = (i - 2) ? 1 : 0
        sum += invert + direct * 3
        // Wide integer literals use the constant pool. Preserve the low bits.
        local wide = (i & 2) ? 9007199254740993 : 9007199254741007
        sum += wide & 31
        while (v != 0) {
            sum += v % divisor
            v = v / divisor
        }
    }
    return sum
}

// Neither a trapping expression nor a second live result may be lost
// when converting short integer branches to conditional selects.
function guarded_choice(n) {
    local x = 43, y = 7
    for (local i = 0; i < n; ++i) {
        for (local j = -2; j <= 2; ++j) {
            if (j) x = (x + y) / j
            else x = x ^ y
            if (x & 1) { x += 3; y -= x }
            else { y += 2; x = x ^ y }
            y = y & 1023
        }
    }
    return x + y * 97
}

foreach (n in [13, 1025, 0, 1, -2, 71]) {
    print("VALUE " + accumulate_words(-16842957, n) + "\n")
    print("VALUE " + guarded_choice(n) + "\n")
}
foreach (d in [3, -5, 2, 0, -3, 9]) {
    local answer = null
    try {
        answer = signed_steps(83, d)
    } catch (err) {
        if (d != 0) throw err
        answer = err
    }
    assert((typeof answer == "string") == (d == 0))
    print("VALUE " + answer + "\n")
}
