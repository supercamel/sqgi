// Exercise GIO socket polling and the immutable buffers used for writes.
// Keep connection setup and changes of readiness outside the timed region.
local GLib = import("GLib"), Gio = import("Gio")
local iterations = 100000
foreach (arg in vargv)
    if (arg.find("--iterations=") == 0) iterations = arg.slice(13).tointeger()
if (iterations <= 0) throw "iterations must be positive"

local listener = Gio.SocketListener.new()
local address = Gio.InetSocketAddress.new(Gio.InetAddress.new_from_string("127.0.0.1"), 0)
local bound = listener.add_address(address, Gio.SocketType.stream, Gio.SocketProtocol.tcp, null)
local client = Gio.SocketClient.new()
client.set_enable_proxy(false)
client.set_timeout(3)
local left = client.connect_to_host("127.0.0.1", bound.get_port(), null)
local right = listener.accept(null)[0]
listener.close()
right.get_socket().set_timeout(3)
local connections = [left, right]
local sockets = [left.get_socket(), right.get_socket()]
local io = GLib.IOCondition, activity = io.in | io.hup | io.err

local function lookup(n) {
    local sum = 0
    for (local i = 0; i < n; ++i)
        if (connections[i & 1].get_socket().condition_check(activity)) sum += (i & 1) + 1
    return sum
}
local function retained(n) {
    local sum = 0
    for (local i = 0; i < n; ++i)
        if (sockets[i & 1].condition_check(activity)) sum += (i & 1) + 1
    return sum
}
local function signal(from, to) {
    from.get_output_stream().write_all("x", null)
    if (!to.get_socket().condition_timed_wait(io.in, 3000000, null)) throw "readiness timeout"
}
local function drain(conn) {
    if (conn.get_input_stream().read_bytes(1, null).get_data() != "x") throw "unexpected data"
}

local function measure(name, run, expected) {
    for (local i = 0; i < 5; ++i)
        if (run(iterations) != expected) throw name + " warm checksum"
    local start = GLib.get_monotonic_time()
    local result = run(iterations)
    local elapsed = GLib.get_monotonic_time() - start
    if (result != expected) throw name + " checksum"
    print(format("BENCH\t%s\t%d\t%.9f\t%d\n", name, iterations,
        elapsed.tofloat() / iterations, result))
}

// Only the odd positions are readable. Weight the positions differently
// so that polling the wrong endpoint also changes an even-sized checksum.
signal(left, right)
local expected = 2 * (iterations / 2)
measure("socket_lookup", lookup, expected)
measure("socket_retained", retained, expected)
drain(right)
signal(right, left)
if (lookup(7) != 4 || retained(7) != 4) throw "readiness changed"
drain(left)
if (lookup(2) || retained(2)) throw "socket still readable"
left.close(null)
right.close(null)

// A binary fragment and a short HTTP response exercise both lengths.
// Check the full contents outside the timed loop.
local payloads = ["a\0b\xff", "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n\r\n{\"id\":42}"]
local function snapshot(n) {
    local total = 0
    for (local i = 0; i < n; ++i)
        total += GLib.Bytes.new(payloads[i & 1]).get_size()
    return total
}
foreach (data in payloads)
    if (GLib.Bytes.new(data).get_data() != data) throw "snapshot contents"
measure("bytes_snapshot", snapshot, (iterations / 2) * 64 + (iterations & 1) * 4)
