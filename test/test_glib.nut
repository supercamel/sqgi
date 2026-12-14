// test/test_glib.nut — Basic GLib import and function call
local GLib = import("GLib");
print("GLib version: " + GLib.MAJOR_VERSION + "." + GLib.MINOR_VERSION + "\n");

local clock = GLib.get_monotonic_time
local wall = GLib.get_real_time
local t = clock()
local now = wall()
assert(typeof t == "integer" && typeof now == "integer")
if (_intsize_ == 8) assert(now > 2147483647)

foreach (name in ["get_monotonic_time", "get_real_time"]) {
    local fn = GLib[name]
    local msg = null
    try { fn(0) } catch (e) { msg = e }
    assert(msg == name + ": wrong number of arguments (got 1, expected 0 or 0)")
    assert(typeof fn.call(null) == "integer")
    local info = fn.getinfos()
    assert(info.native && info.name == name && info.paramscheck == 0)
    local owner = {}
    local bound = fn.bindenv(owner)
    assert(typeof bound() == "integer")
}
// Resolve the live method even when a warm call site alternates between
// native getters, a replacement method and a closure that throws.
local source = {read = clock}
local sample = function() { local value = source.read(); return value }
for (local i = 0; i < 256; ++i) assert(typeof sample() == "integer")
source.read = function() { return -17 }
assert(sample() == -17)
source.read = wall
if (_intsize_ == 8) assert(sample() > 2147483647)
source.read = function() { throw "changed" }
local error = null
try { sample() } catch (e) { error = e }
assert(error == "changed")
source.read = clock
assert(typeof sample() == "integer")

local worker = newthread(function() {
    suspend(clock())
    return clock()
})
local before = worker.call()
collectgarbage()
GLib.usleep(2000)
local after = worker.wakeup()
if (_intsize_ == 8) assert(t <= before && before < after && after <= clock())

// One visible OUT replaces the boolean return. Errors and argument failures
// must leave the cached call usable, even on a different Squirrel thread.
local signed = GLib.ascii_string_to_signed
local unsigned = GLib.ascii_string_to_unsigned
foreach (text in ["42x", "", "256", "-1"]) {
    local rejected = false
    try { signed(text, 10, 0, 255) }
    catch (e) { rejected = e instanceof sqgi.GError }
    assert(rejected && signed("255", 10, 0, 255) == 255)
}
foreach (bad in [null, {}]) {
    local rejected = false
    try { signed(bad, 10, 0, 255) } catch (e) { rejected = true }
    assert(rejected && signed("-2A", 16, -128, 127) == -42)
}
local child = newthread(function() {
    suspend(unsigned("ff", 16, 0, 255))
    return signed("-100", 2, -4, 0)
})
assert(child.call() == 255 && unsigned("11", 2, 0, 3) == 3 && child.wakeup() == -4)
if (_intsize_ == 8) assert(unsigned("18446744073709551615", 10, 0, -1) == -1)
print("test_glib.nut passed\n");
