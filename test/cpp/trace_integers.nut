// Force nested traces with aliased temporary operands. Repeat the same
// branch before crossing the clamp bounds and changing comparison outcomes.
class Part {
    bias = 5
    function transform(x, n) {
        local a = -(x * 7 + this.bias)
        local b = ~(x - this.bias)
        return (a << n) ^ (b >>> (n+1)) ^ (a >> n) ^ b
    }
    function bounds(x, lo, hi) { return clamp(x, lo, hi) + min(x, hi) - max(x, lo) + abs(x) }
    function fraction(x, y) { return ((x % y) ^ (x / y)) + this.bias }
    function combine(x, y) { return (x * 0.5 + y) + ((x < y) ? 0.25 : -0.25) }
}
class Graph {
    part = null
    ticks = 0
    constructor() { this.part = Part() }
    function shiftTrace(x, n) {
        this.ticks++
        return this.part.transform(x, n) + this.part.transform(x-1, n+1)
    }
    function clampTrace(x, lo, hi) {
        this.ticks++
        return this.part.bounds(x,lo,hi) + this.part.bounds(x+1,lo,hi)
    }
    function divisionTrace(x, y) {
        this.ticks++
        local a = this.part.fraction(x,y)
        return a + this.part.fraction(x+3,y)
    }
    function mixedTrace(x, y) {
        this.ticks++
        return this.part.combine(x,y) + this.part.combine(x+1,y-0.25)
    }
    function orderTrace(x, y) {
        this.ticks++
        local order = x <=> y
        local value = (x == y) ? x : y
        return this.part.transform(value, order) + ((x != y) ? order : 42)
    }
}
local g = Graph()
local low = -9223372036854775807 - 1
local data = [1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,
              -1, 0, -2, 65, 64, 63, 5, 9, 9007199254740993, low, low+1, 9223372036854775807]
foreach (i,x in data) {
    local s = g.shiftTrace(x,x)
    local c = g.clampTrace(x,10,-2)
    local f = g.mixedTrace(x,5.25)
    local o = g.orderTrace(x,9)
    // A failing division must replay the preceding tick exactly once.
    local d = 0
    try { d = g.divisionTrace(x, x == low ? -1 : x) }
    catch(e) { d = -999 }
    printf("VALUE %d %d %d %.17g %d %d %d\n", i, s, c, f, o, d, g.ticks)
}
