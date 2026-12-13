// Check that a missed guard replays a mutation exactly once. The two output
// groups are large enough to exercise batched scalar field publication.
class OutputGroup {
    a = null
    b = null
    c = null
    d = null
    function put(x) {
        this.a = x
        this.b = x + 1
        this.c = x + 0.25
        this.d = false
        return this.b
    }
}

function scaler(factor) {
    return function(x) { return factor * x + 2 }
}

class Pipeline {
    ticks = 0
    left = null
    right = null
    scale = null
    constructor() {
        this.left = OutputGroup()
        this.right = OutputGroup()
        this.scale = scaler(3)
    }
    function publishSample(values, index) {
        this.ticks++
        local a = this.left.put(this.ticks)
        local b = this.right.put(this.scale(values[index]) + values.len())
        return a + b + this.left.a + this.right.b + values[0]
    }
}

local p = Pipeline()
local second = p.right
local data = [11, 13, 17, 19]
for (local i = 0; i < 96; ++i) {
    if (i == 16) p.scale = scaler(-5)
    if (i == 24) p.right = p.left
    if (i == 32) p.right = second
    if (i == 40) p.left.c = [6, 7]  // reference in a write-only field
    if (i == 48) data.append(23)
    if (i == 56) data.pop()
    if (i == 64) data[1] = 2.5
    if (i == 72) data[1] = 5
    local index = i & 3
    if (i == 80) index = -1
    if (i == 81) index = data.len()
    if (i == 82) index = 9223372036854775807
    local value = null
    try { value = p.publishSample(data, index) }
    catch (e) { value = "miss" }
    assert(p.ticks == i + 1)
    printf("VALUE %d %s %d %s %s %s %s %s\n", i, value.tostring(), p.ticks,
           p.left.a.tostring(), p.left.b.tostring(), p.left.c.tostring(),
           p.right.a.tostring(), p.right.d.tostring())
}

// Two closures may have the same bytecode but different captured cells.
// Switching to a bound environment or a new function must invalidate the path.
class Dispatch {
    ticks = 0
    function adjust(x) { return x * 3 + this.ticks }
    function callSelected(callbacks, index, x) {
        this.ticks++
        local choices = [x + 7, x - 5]
        local value = callbacks[index](choices[index])
        choices = null
        if (x) value += 13
        if (x >= 4) value -= x
        return this.adjust(value)
    }
}

local d = Dispatch()
local callbacks = [scaler(3), scaler(-5)]
local env = { offset = 9 }
for (local i = 0; i < 96; ++i) {
    if (i == 8) callbacks[0] = scaler(13)
    if (i == 32) callbacks[0] = scaler(7)
    if (i == 48) callbacks[1] = function(x) { return x - 11 }
    if (i == 64) callbacks[0] = (function(x) { return x + this.offset }).bindenv(env)
    if (i == 80) callbacks[0] = scaler(3)
    local value = d.callSelected(callbacks, i < 16 ? 0 : (i & 1), i < 16 ? 3 : (i + 3) % 9)
    assert(d.ticks == i + 1)
    printf("VALUE %d %d %d\n", i, value, d.ticks)
}
