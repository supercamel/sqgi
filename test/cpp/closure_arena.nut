// Distinct factories must keep separate state even when the selected
// callback changes. Re-entering the kernel must create fresh captures.
function make_meter(seed) {
    local state = seed
    return function(delta) { state += delta; return state }
}

function sample_pair(x, fn) {
    local a = fn(x)
    return a + fn(1)
}

function meter_pair(n, divisor) {
    local a = make_meter(1), b = make_meter(11)
    local sum = 0
    for (local i = 0; i < n; ++i) {
        local fn = (i & 2) == 0 ? a : b
        sum += sample_pair(i & 7, fn)
    }
    return sum / divisor
}

function shared_meter(n) {
    local state = 2
    local add = function(x) { state += x }
    local drain = function() { state = state & 255; return state }
    local sum = 0
    for (local i = 0; i < n; ++i) {
        add(i)
        if (i & 1) add(3)
        sum += drain()
    }
    return sum + state
}

function meter_args(x, ...) {
    local total = x
    for (local k = 0; k < vargv.len(); ++k) total += vargv[k] * (k + 1)
    return total
}

function meter_batch(n) {
    local sum = 0
    for (local i = 0; i < n; ++i) sum += meter_args(i, 3, i & 1)
    return sum
}

// Inlining a generator must preserve each yield and reset its frame.
function readings(x) {
    for (local k = 0; k < 3; ++k) {
        if ((x + k) & 1) yield x - k
        else yield k
    }
}

function calibrate(x, offset = 3) { return x + offset }

function streamed_meter(n) {
    local total = 0
    for (local i = 0; i < n; ++i) {
        local x = calibrate(i)
        foreach (reading in readings(x)) total += reading
    }
    return total
}

function escaped_meter(n) {
    local state = n
    return function(x) { state += x; return state }
}

foreach (n in [1, 1600, 2048, 0, -2, 7, 163, 9]) {
    print(format("VALUE %d %d %d %d %d\n", n, meter_pair(n, 2), shared_meter(n), meter_batch(n), streamed_meter(n)))
}

local caught = 0
try { meter_pair(128, 0) } catch (e) { caught++ }
if (caught != 1) throw "lost late division error"
print(format("VALUE %d %d\n", caught, meter_pair(128, 1)))

local original = make_meter
make_meter = function(seed) { return function(x) { return seed - x } }
print(format("VALUE %d\n", meter_pair(7, 1)))
make_meter = original
print(format("VALUE %d\n", meter_pair(7, 1)))

local first = escaped_meter(4), second = escaped_meter(6)
print(format("VALUE %d %d %d\n", first(1), second(10), first(2)))

local original_readings = readings
readings = function(x) { yield x * 2 }
print(format("VALUE %d\n", streamed_meter(19)))
readings = original_readings
calibrate = function(x, offset = 6) { return x + offset }
print(format("VALUE %d\n", streamed_meter(19)))
