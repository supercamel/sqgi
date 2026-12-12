// A native callback must outlive the coroutine that registered it.
local GLib = import("GLib")
local called = 0
async function install_callback() {
    GLib.idle_add(0, function() { called++; return false })
}
install_callback()
collectgarbage()
collectgarbage()
GLib.MainContext.default().iteration(false)
if (called != 1) throw "native callback did not run after async completion"

// Legacy calls may supply closure data and a destroy callback explicitly.
// The binding replaces the destroy notifier to manage its own callback data;
// the unused script closure must be released when registration returns.
local legacy_called = 0
function install_legacy_callback() {
    local marker = {}
    local weak = marker.weakref()
    GLib.idle_add(0, function() { legacy_called++; return false },
                  null, function(_) { return marker })
    return weak
}
// Finish the installing thread so caller temporaries cannot keep the
// discarded closure alive during the weak-reference check.
local unused = newthread(install_legacy_callback).call()
collectgarbage()
assert(unused.ref() == null, "overridden destroy callback must not retain its closure")
GLib.MainContext.default().iteration(false)
assert(legacy_called == 1, "legacy callback did not run")

// The source is the only strong owner of the marker after installation.
// Reading a weak reference from a table resolves it to the object or null.
async function install_repeat(kind, event) {
    local marker = {weight = 5}
    event.marker <- marker.weakref()
    local function repeat_tick() {
        local sum = marker.weight
        for (local i = 0; i < 64; ++i) sum += i
        event.total += sum
        event.calls += 1
        return event.calls < 3
    }
    if (kind == 0) event.id = GLib.timeout_add(0, 0, repeat_tick)
    else if (kind == 1) event.id = GLib.idle_add(0, repeat_tick)
    else event.id = sqgi.timeout_add(0, repeat_tick)
}

function check_repeating_lifetime() {
    local context = GLib.MainContext.default()
    foreach (kind in [0, 1, 2]) {
        foreach (cancel in [false, true]) {
            local event = {id = 0, calls = 0, total = 0}
            install_repeat(kind, event)
            collectgarbage()
            assert(event.id != 0 && event.marker != null, "registration lost its capture")
            for (local i = 0; i < 32 && event.calls == 0; ++i) context.iteration(false)
            collectgarbage()
            assert(event.calls == 1 && event.marker != null, "first tick lost its capture")
            if (cancel) {
                local removed = kind == 2 ? sqgi.source_remove(event.id) : GLib.source_remove(event.id)
                assert(removed, "could not cancel repeating source")
            }
            for (local i = 0; i < 32; ++i) context.iteration(false)
            collectgarbage()
            local expected = cancel ? 1 : 3
            assert(event.calls == expected && event.total == 2021 * expected, "wrong repeat count")
            assert(context.find_source_by_id(event.id) == null, "source still registered")
            assert(event.marker == null, "stopped source retained its capture")
        }
    }
}
check_repeating_lifetime()

// Retire a running source, then re-enter the same callback with different
// captures before returning true. The removed source must stay removed.
async function install_retiring(kind, event, depth) {
    local marker = {bias = 10 + depth}
    event.markers.append(marker.weakref())
    local function retire_tick() {
        local context = GLib.MainContext.default()
        local id = event.ids[depth]
        local removed = kind == 2 ? sqgi.source_remove(id) : GLib.source_remove(id)
        event.order.append(removed ? depth : -1)
        collectgarbage()
        if (depth == 0) {
            install_retiring(kind, event, 1)
            for (local spin = 0; spin < 32 && event.order.len() < 2; ++spin)
                context.iteration(false)
            collectgarbage()
        }
        local sum = marker.bias
        for (local i = 0; i < 128; ++i) sum += i
        event.order.append(sum)
        return true
    }
    local id = kind == 0 ? GLib.timeout_add(0, 0, retire_tick) :
               kind == 1 ? GLib.idle_add(0, retire_tick) : sqgi.timeout_add(0, retire_tick)
    event.ids.append(id)
}
function check_retiring() {
    local context = GLib.MainContext.default()
    foreach (kind in [0, 1, 2]) {
        local event = {ids = [], markers = [], order = []}
        install_retiring(kind, event, 0)
        collectgarbage()
        for (local spin = 0; spin < 32; ++spin) context.iteration(false)
        collectgarbage()
        local order = event.order
        assert(order.len() == 4 && order[0] == 0 && order[1] == 1 &&
               order[2] == 8139 && order[3] == 8138, "nested removal or capture order")
        for (local depth = 0; depth < 2; ++depth) {
            assert(context.find_source_by_id(event.ids[depth]) == null, "removed source restarted")
            assert(event.markers[depth] == null, "running source retained capture after return")
        }
    }
}
check_retiring()
print("test_callback_async_lifetime.nut passed\n")
