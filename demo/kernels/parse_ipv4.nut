local m = import("parse_ipv4.sqk")
local D = import("support.nut")

foreach (text, expected in {
    "0.0.0.0": 0,
    "127.0.0.1": 2130706433,
    "192.0.2.42": 3221226026,
    "255.255.255.255": 4294967295
}) {
    local address = m.parse_ipv4(text)
    D.check(address == expected, text)
    print(text + " -> " + address + "\n")
}
foreach (text in ["", "1.2.3", "1..2.3", "0.0.0.", "1.2.3.4.5", "1.2.3.256",
                  "1.2.3.04", "1.2.3.4\x00", "1.2.3.\xff"]) {
    D.check(m.parse_ipv4(text) == -1, "invalid IPv4 input")
}
