// test/test_signal_async_connect.nut
//
// Regression test: a signal handler connected from inside an `async function`
// must keep working after the async coroutine thread that registered it has
// finished and been garbage-collected.
//
// `async function` bodies run on a fresh Squirrel coroutine thread (sq_newthread).
// sqgi_signal_connect used to stash that calling HSQUIRRELVM in the GClosure.
// Once the coroutine completed and was collected, a later signal emit (or
// disconnect) dispatched the marshal against the freed thread VM, causing a
// use-after-free / segfault. The connect path must anchor to the long-lived
// root VM instead.

local Gio = import("Gio")

function check(cond, msg) { if (!cond) throw "[FAIL] " + msg }

fired <- 0

local c = Gio.Cancellable.new()

// Connect the handler from within an async coroutine thread.
async function install_handler() {
    c.connect("cancelled", function() { ::fired += 1 })
}

install_handler()

// Force the async coroutine thread to be torn down so a stale VM pointer
// would now dangle.
collectgarbage()
collectgarbage()

// Emit the signal from the main VM thread. Pre-fix this dereferenced the
// freed coroutine VM stored in the closure and crashed.
c.cancel()

check(fired == 1, "handler connected from async thread must fire, fired=" + fired)

// A detail signal also passes a parameter to the script. Disconnect
// inside the handler and keep using its captured data after collection.
async function watch_id(app, state) {
    local marker = {start = 17}
    state.marker <- marker.weakref()
    local function id_changed(pspec) {
        app.disconnect(state.id)
        collectgarbage()
        local total = marker.start
        for (local i = 0; i < 128; ++i) total += i
        state.result = total
        state.name = pspec.name
        state.calls = state.calls + 1
    }
    state.id <- app.connect("notify::application-id", id_changed)
}
function check_detail_signal() {
    local app = Gio.Application.new("org.sqgi.jit.first", 0)
    local state = {calls = 0, result = 0, name = null}
    watch_id(app, state)
    collectgarbage()
    check(state.marker != null, "registration lost the captured object")
    app.set_application_id("org.sqgi.jit.second")
    collectgarbage()
    app.set_application_id("org.sqgi.jit.third")
    check(state.calls == 1 && state.result == 8145, "wrong signal count or result")
    check(state.name == "application-id" || state.name == "application_id", "wrong property name")
    check(state.marker == null, "disconnected signal retained its capture")
}
check_detail_signal()

print("test_signal_async_connect.nut passed\n")
