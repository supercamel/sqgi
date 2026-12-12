function sum_first(values, n) {
    local sum = 0
    for (local i = 0; i < n; ++i) sum += values[0]
    return sum
}

class CountReads {
    reads = 0
    function _get(key) {
        ::assert(key == 0)
        ++this.reads
        return 2
    }
}

assert(sum_first([3], 70) == 210)
assert(sum_first([3], 70) == 210)
local receiver = CountReads()
assert(sum_first(receiver, 70) == 140)
assert(receiver.reads == 70)
print("test_jit_loop_stats.nut passed\n")
