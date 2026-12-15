// The PREPCALLK for to_string can see two references to the old receiver,
// one in the scratch register and one in the next call's receiver slot.
// Replacing the first can make replacing the second a final release.
local Gio = import("Gio")
local function checkAddress(ip) {
    local actual = Gio.InetSocketAddress.new_from_string(ip, 0).get_address().to_string()
    if (actual != ip) throw "wrong receiver in chained GIO call"
}

// Warm the method caches, alternating values so a stale result also fails.
for (local i = 0; i < 64; ++i) {
    checkAddress((i & 1) ? "127.0.0.1" : "127.0.0.2")
}
print("test_gio_method_chain.nut passed\n")
