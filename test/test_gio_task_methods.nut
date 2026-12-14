// The natural awaitable method, callback form and explicit adapters share
// the same stream APIs. All completions here use in-memory streams.
local Gio = import("Gio")
local GLib = import("GLib")
local loop = GLib.MainLoop.new(null, false)
local payload = "a\0b\xff"
local body = GLib.Bytes.new(payload)
local function stream() { return Gio.MemoryInputStream.new_from_bytes(body) }

// A borrowed data pointer must be copied before its owner is collected.
local snapshot = GLib.Bytes.new(payload + payload).get_data()
collectgarbage()
assert(snapshot == payload + payload)
local badArity = false
try { body.get_data(1) } catch (e) { badArity = e.tostring().contains("wrong number of arguments") }
assert(badArity && body.get_data() == payload)

local exercise = async function() {
    local input = stream()
    local a = input.read_bytes_async(2, 0)
    local b = stream().read_bytes_async(4, 0, null)
    collectgarbage()
    assert(a.__cancellable instanceof Gio.Cancellable)
    assert(a.__cancellable != b.__cancellable)
    assert((await a).get_data() == "a\0")
    assert((await b).get_data() == payload)
    local token = Gio.Cancellable.new()
    token.cancel()
    // A trailing token is stripped by the wrapper, the task owns its own.
    local c = input.read_bytes_async(2, 0, token)
    assert(!c.__cancellable.is_cancelled())
    assert((await c).get_data() == payload.slice(2))
    assert((await input.read_bytes_async(2, 0)).get_size() == 0)
    input.close(null)
    local error = null
    try { await input.read_bytes_async(2, 0) } catch (e) { error = e }
    assert(error instanceof sqgi.GError && error.code == Gio.IOErrorEnum.closed)

    local output = Gio.MemoryOutputStream.new_resizable()
    assert((await output.write_bytes_async(body, 0)) == payload.len())
    output.close(null)
    assert(output.steal_as_bytes().get_data() == payload)

    input = stream()
    local cancelled = input.read_bytes_async(1, 0)
    cancelled.cancel("first")
    cancelled.cancel("late")
    error = null
    try { await cancelled } catch (e) { error = e }
    assert(error.__cancelled && error.reason == "first")
    assert(cancelled.__cancellable.is_cancelled())
    // Permit the native finish to drain before checking the original result.
    await sqgi.sleep(1)
    assert(!input.has_pending() && cancelled.__error == error)

    local raw = sqgi.Task()
    stream().read_bytes_async(4, 0, null, function(src, result) {
        raw.resolve(src.read_bytes_finish(result))
    })
    assert((await raw).get_data() == payload)

    local original = sqgi.gio_async
    local calls = 0
    sqgi.gio_async = function(init, finish) {
        ++calls
        return original(init, finish)
    }
    local wrapped = stream().read_bytes_async(1, 0)
    sqgi.gio_async = original
    assert(calls == 1 && (await wrapped).get_data() == "a")

    local factory = sqgi.Task
    calls = 0
    sqgi.Task = function() { ++calls; return factory() }
    wrapped = stream().read_bytes_async(2, 0)
    sqgi.Task = factory
    assert(calls == 1 && (await wrapped).get_data() == "a\0")

    // An explicit callback followed by user data must still see the source.
    local explicit = factory()
    stream().read_bytes_async(4, 0, null, function(src, result) {
        explicit.resolve(src.read_bytes_finish(result))
    }, null)
    assert((await explicit).get_data() == payload)

    // A single priority argument also returns a Task.
    assert((await stream().close_async(0)) == true)

    // Preserve _typeof side effects and callback precedence. An instance
    // can report "function" even in the penultimate position.
    local inspected = 0
    local Callback = class {
        function _typeof() { ++inspected; return "function" }
    }
    local probe = {
        op_async = sqgi.__make_async_wrapper("op"),
        op_async_raw = function(cb, data) { return data }
    }
    assert(probe.op_async(Callback(), 42) == 42 && inspected == 1)

    // Non-GI methods with matching names retain dynamic invocation and
    // observe changes to the finish method while a task is pending.
    local ready = null
    local fake = {
        op_async = sqgi.__make_async_wrapper("op"),
        op_async_raw = function(n, cancellable, cb) { ready = cb },
        op_finish = @(v) v - 1
    }
    local pending = fake.op_async(7)
    fake.op_finish = @(v) v + 1
    ready(fake, 20)
    assert((await pending) == 21)
    return true
}

local ok = false, err = null
exercise().then(function(value) { ok = value; loop.quit() },
                function(e) { err = e; loop.quit() })
sqgi.timeout_add(5000, function() { loop.quit(); return false })
loop.run()
if (err != null) throw err
assert(ok)
print("test_gio_task_methods.nut passed\n")
