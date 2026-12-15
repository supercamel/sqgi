// Watch an accepted TCP socket from an async frame, as a TLS server does.
local GLib = import("GLib"), Gio = import("Gio")
local loop = GLib.MainLoop.new(null, false)
local incoming = GLib.IOCondition.in, outgoing = GLib.IOCondition.out
local function rejects(fn) {
    local error = null
    try { fn() } catch (e) { error = e }
    assert(typeof error == "string" && error.contains("socket_add_watch"))
}

async function exercise() {
    local listener = Gio.SocketListener.new()
    local addr = Gio.InetSocketAddress.new(Gio.InetAddress.new_from_string("127.0.0.1"), 0)
    local bound = listener.add_address(addr, Gio.SocketType.stream, Gio.SocketProtocol.tcp, null)
    local client = Gio.SocketClient.new()
    client.set_enable_proxy(false)
    client.set_timeout(3)
    local sender = client.connect_to_host("127.0.0.1", bound.get_port(), null)
    local peer = listener.accept(null)[0]
    listener.close()
    local socket = peer.get_socket()
    local activity = incoming | GLib.IOCondition.hup | GLib.IOCondition.err
    local check = socket.condition_check
    assert(socket.condition_check(activity) == 0)
    assert(check.call(socket, outgoing) & outgoing)
    assert(socket.condition_check(incoming.tofloat()) == 0)
    foreach (bad in [@() socket.condition_check(), @() socket.condition_check(null),
                     @() socket.condition_check(activity, 0), @() check.call({}, activity)]) {
        local rejected = false
        try { bad() } catch (_) { rejected = true }
        assert(rejected)
    }
    local unexpected = 0
    local function forbidden(_, flags) { ++unexpected; return false }
    rejects(@() sqgi.socket_add_watch())
    foreach (x in [null, {}, GLib.Bytes.new("a"), peer]) {
        rejects(@() sqgi.socket_add_watch(x, incoming, forbidden))
        rejects(@() sqgi.socket_add_watch(socket, incoming, forbidden, x == null ? 1 : x))
    }
    foreach (mask in [0, -1, 65536, "in", 1.0])
        rejects(@() sqgi.socket_add_watch(socket, mask, forbidden))
    rejects(@() sqgi.socket_add_watch(socket, incoming, null))

    // Only writable right now. The callback must see the delivered flags.
    local writable = sqgi.Task(), calls = 0
    local id = sqgi.socket_add_watch(socket, incoming | outgoing, function(sock, flags) {
        ++calls
        writable.resolve([sock, flags])
        return false
    }, null)
    assert(typeof id == "integer" && id > 0)
    local ready = await writable
    assert(ready[0] == socket && (ready[1] & outgoing) && !(ready[1] & incoming))

    local cancel = Gio.Cancellable.new()
    sqgi.socket_add_watch(socket, incoming, forbidden, cancel)
    cancel.cancel()
    sqgi.socket_add_watch(socket, outgoing, forbidden, cancel)
    assert(sqgi.source_remove(sqgi.socket_add_watch(socket, outgoing, forbidden)))
    local self = null, removed = 0
    self = sqgi.socket_add_watch(socket, outgoing, function(sock, flags) {
        if (sqgi.source_remove(self)) ++removed
        return true
    })

    local twice = sqgi.Task(), received = []
    sqgi.socket_add_watch(socket, incoming, function(sock, flags) {
        received.append(flags)
        if (received.len() == 1) return true
        twice.resolve(true)
        return false
    })
    collectgarbage()
    // Keep the data unread so a retained watch will be dispatched again.
    sender.get_output_stream().write_all("x", null)
    await twice
    await sqgi.sleep(5)
    assert(calls == 1 && unexpected == 0 && removed == 1)
    assert(received.len() == 2 && (received[0] & incoming) && (received[1] & incoming))
    assert(check.call(socket, activity) & incoming)
    assert(!(sender.get_socket().condition_check(activity) & incoming))
    assert((await peer.get_input_stream().read_string_async(1)) == "x")
    assert(socket.condition_check(activity) == 0)
    peer.close(null)
    sender.close(null)
    rejects(@() sqgi.socket_add_watch(socket, incoming, forbidden))
    return true
}
local done = false, failed = null
exercise().then(function(result) { done = result; loop.quit() },
                function(error) { failed = error; loop.quit() })
sqgi.timeout_add(5000, function() { loop.quit(); return false })
loop.run()
if (failed != null) throw failed
assert(done)
print("test_socket_watch.nut passed\n")
