local GLib = import("GLib"), Gio = import("Gio")
local loop = GLib.MainLoop.new(null, false)
local payload = "a\0\xff\0"
local function stream() {
    return Gio.MemoryInputStream.new_from_bytes(GLib.Bytes.new(payload))
}
local function invalid(fn) {
    local err = null
    try { fn() } catch (e) { err = e }
    assert(typeof err == "string" && err.contains("read_string_async"))
}
local input = stream()
foreach (bad in [null, 0, -1, "1", 1.5, true, 9223372036854775807])
    invalid(@() input.read_string_async(bad))
invalid(@() input.read_string_async())
invalid(@() input.read_string_async(1, null))
invalid(@() input.read_string_async(1, 2147483648))
invalid(@() input.read_string_async(1, -2147483649))
invalid(@() input.read_string_async(1, 0, null))
invalid(@() input.read_string_async.call(GLib.Bytes.new("x"), 1))
assert(!input.has_pending())

local exercise = async function() {
    local a = input.read_string_async(2)
    local b = stream().read_string_async(1024, 0)
    assert(!a.__done && a.__cancellable != b.__cancellable)
    collectgarbage()
    assert((await a) == "a\0" && (await b) == payload)
    assert((await input.read_string_async(3)) == "\xff\0")
    assert((await input.read_string_async(1)) == "")
    assert((await a) == "a\0")
    input.close(null)
    local error = null
    try { await input.read_string_async(8) } catch (e) { error = e }
    assert(error instanceof sqgi.GError && error.code == Gio.IOErrorEnum.closed)

    // A buffered stream may read ahead. The next operation must see
    // the buffered bytes even after the underlying input reaches EOF.
    local wrapped = Gio.BufferedInputStream.new_sized(stream(), 32)
    assert((await wrapped.read_string_async(1)) == "a")
    collectgarbage()
    assert((await wrapped.read_string_async(32)) == "\0\xff\0")
    assert((await wrapped.read_string_async(32)) == "")
    wrapped.close(null)

    local server = Gio.SocketListener.new()
    local addr = Gio.InetSocketAddress.new(Gio.InetAddress.new_from_string("127.0.0.1"), 0)
    local bound = server.add_address(addr, Gio.SocketType.stream, Gio.SocketProtocol.tcp, null)
    local client = Gio.SocketClient.new()
    client.set_enable_proxy(false)
    client.set_timeout(3)
    local conn = client.connect_to_host("127.0.0.1", bound.get_port(), null)
    local peer = server.accept(null)[0]
    server.close()
    local sender = conn.get_output_stream(), reader = peer.get_input_stream()

    // With a thread-default context GIO must complete the read there.
    // Running only the default loop cannot consume the pending byte.
    local context = GLib.MainContext.new()
    context.push_thread_default()
    local other = reader.read_string_async(1)
    context.pop_thread_default()
    sender.write_all("x", null)
    await sqgi.sleep(1)
    assert(!other.__done && reader.has_pending())
    local deadline = GLib.get_monotonic_time() + 2000000
    while (!other.__done && GLib.get_monotonic_time() < deadline) {
        if (!context.iteration(false)) await sqgi.sleep(1)
    }
    assert(other.__done && !reader.has_pending())
    assert((await other) == "x")

    local first = reader.read_string_async(32)
    assert(reader.has_pending())
    error = null
    try { await reader.read_string_async(1) } catch (e) { error = e }
    assert(error instanceof sqgi.GError && error.code == Gio.IOErrorEnum.pending)
    assert(reader.has_pending() && !first.__done)
    first.cancel("first")
    first.cancel("late")
    try { await first } catch (e) { error = e }
    assert(error.__cancelled && error.reason == "first")
    assert(first.__cancellable.is_cancelled())
    while (reader.has_pending()) await sqgi.sleep(1)
    assert(first.__error == error)

    // Cancelling the underlying operation directly propagates GIO's error.
    local native = reader.read_string_async(8, 0)
    native.__cancellable.cancel()
    error = null
    try { await native } catch (e) { error = e }
    assert(error instanceof sqgi.GError && error.code == Gio.IOErrorEnum.cancelled)
    assert(!reader.has_pending())

    // A blocked socket read yields. Short reads preserve all binary bytes.
    local pending = reader.read_string_async(3)
    await sqgi.sleep(1)
    assert(!pending.__done)
    sender.write_all(payload, null)
    local received = await pending
    assert(received.len() > 0 && received.len() <= 3)
    while (received.len() < payload.len()) received += await reader.read_string_async(8)
    assert(received == payload)
    // Both directions may be pending at the same time. Reusing the VM's
    // scratch space must never change a result we already received.
    local back = conn.get_input_stream(), reply = peer.get_output_stream()
    local held = []
    foreach (size in [65535, 65536, 65537]) {
        local x = reader.read_string_async(size)
        local y = back.read_string_async(65536)
        sender.write_all("\0", null)
        reply.write_all("\xff", null)
        held.append([x, y])
        assert((await y) == "\xff")
        assert((await x) == "\0")
    }
    collectgarbage()
    foreach (pair in held) {
        assert((await pair[0]) == "\0")
        assert((await pair[1]) == "\xff")
    }
    conn.close(null)
    assert((await reader.read_string_async(8)) == "")
    peer.close(null)
    return true
}
local ok = false, err = null
exercise().then(function(v) { ok = v; loop.quit() },
                function(e) { err = e; loop.quit() })
sqgi.timeout_add(5000, function() { loop.quit(); return false })
loop.run()
if (err != null) throw err
assert(ok)
print("test_gio_read_string.nut passed\n")
