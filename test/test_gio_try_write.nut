local GLib = import("GLib"), Gio = import("Gio")
local payload = "a\0b\xff"
local function rejects(fn, code = null) {
    local error = null
    try { fn() } catch (e) { error = e }
    if (code == null) assert(typeof error == "string" && error.contains("try_write"))
    else assert(error instanceof sqgi.GError && error.code == code)
}

local out = Gio.MemoryOutputStream.new_resizable()
local bytes = GLib.Bytes.new(payload)
local alias = bytes.ref()
bytes = null
collectgarbage()
assert(out.try_write(alias) == payload.len())
assert(out.try_write("", null) == 0)
assert(out.try_write(GLib.Bytes.new("")) == 0)
local cancel = Gio.Cancellable.new()
cancel.cancel()
rejects(@() out.try_write(payload, cancel), Gio.IOErrorEnum.cancelled)
rejects(@() out.try_write())
rejects(@() out.try_write(42))
rejects(@() out.try_write(cancel))
rejects(@() out.try_write(alias, alias))
rejects(@() out.try_write(alias, out))
rejects(@() out.try_write(alias, null, 1))
rejects(@() Gio.OutputStream.try_write.call(alias, payload))
rejects(@() Gio.OutputStream.try_write.call(cancel, payload))
assert(out.set_pending())
rejects(@() out.try_write(payload), Gio.IOErrorEnum.pending)
assert(out.has_pending())
out.clear_pending()
assert(out.try_write(payload, Gio.Cancellable.new()) == payload.len())
assert(!out.has_pending())
out.close(null)
rejects(@() out.try_write(payload), Gio.IOErrorEnum.closed)
assert(out.steal_as_bytes().get_data() == payload + payload)

local sink = Gio.MemoryOutputStream.new_resizable()
local buffered = Gio.BufferedOutputStream.new_sized(sink, 4096)
assert(buffered.try_write(payload) == 0 && !buffered.has_pending())
buffered.close(null)
assert(sink.get_data_size() == 0)

// Stop reading until the loopback socket refuses a write. A blocking write
// would hit the timeout. Check every accepted prefix after draining the peer.
local server = Gio.SocketListener.new()
local addr = Gio.InetSocketAddress.new(Gio.InetAddress.new_from_string("127.0.0.1"), 0)
local bound = server.add_address(addr, Gio.SocketType.stream, Gio.SocketProtocol.tcp, null)
local client = Gio.SocketClient.new()
client.set_enable_proxy(false)
client.set_timeout(3)
local conn = client.connect_to_host("127.0.0.1", bound.get_port(), null)
local peer = server.accept(null)[0]
server.close()
peer.get_socket().set_timeout(3)
local sender = conn.get_output_stream(), receiver = peer.get_input_stream()
local block = array(8192, payload).join("") + "!"
local packet = GLib.Bytes.new(block)
local sent = [], total = 0, n = null
while (total < 32 * 1024 * 1024) {
    n = sender.try_write(packet)
    assert(n >= 0 && n <= block.len() && !sender.has_pending())
    if (!n) break
    sent.append(block.slice(0, n))
    total += n
}
assert(total > 0 && n == 0)
local received = [], left = total
while (left) {
    local part = receiver.read_bytes(left < 65536 ? left : 65536, null).get_data()
    assert(part.len() > 0)
    received.append(part)
    left -= part.len()
}
assert(received.join("") == sent.join(""))
// The normal writer can immediately take over using the same packet.
assert(sender.write_bytes(packet, null) == block.len())
conn.close(null)
peer.close(null)
print("test_gio_try_write.nut passed\n")
