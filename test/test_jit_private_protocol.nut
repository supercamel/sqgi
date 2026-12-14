// A failed guard must discard the entire private graph before VM replay.
function check(ok, label) { if (!ok) throw label }
function fails(fn, expected = null) {
    try { fn() }
    catch (e) {
        if (expected != null && e != expected) throw e
        return
    }
    throw "expected failure"
}

function tokenScore(size, n) {
    local flags = array(size, true)
    local valid = function(s) {
        foreach (c in s) if (c < 33 || c > 126 || !flags[c]) return false
        return true
    }
    local names = ["", "\0", "b", "a~", "\xff"]
    local result = 0
    for (local k = 0; k < n; ++k) {
        flags[98] = !flags[98]
        if (valid(names[k % 5])) ++result
    }
    return result
}
function rebound() {
    local flags = array(128, true)
    local valid = function(s) {
        foreach (c in s) if (!flags[c]) return false
        return true
    }
    local score = valid("a") ? 2 : 0
    flags = array(128, false)
    return score + (valid("a") ? 1 : 0)
}
function escaped() {
    local flags = array(128, true)
    local valid = function(s) {
        foreach (c in s) if (!flags[c]) return false
        return true
    }
    return valid
}
function invalidType() {
    local flags = array(128, true)
    local valid = function(s) {
        foreach (c in s) if (!flags[c]) return false
        return true
    }
    flags[97] = null
    return valid("a") ? 1 : 0
}

class Packet {
    bytes = null
    offset = 0
    function take(count) {
        if (count < 0 || count > bytes.len() - offset) throw "short packet"
        local value = 0
        for (local j = 0; j < count; j++) value = (value << 8) | bytes[offset++]
        return value
    }
    function prior() { return bytes[--offset] }
}
function packetValue(mode, width) {
    local reader = Packet()
    if (mode) reader.bytes = "a\0\xff"
    local n = reader.take(width)
    return n + reader.prior() + reader.offset
}

class Pairs {
    rows = null
    constructor() { rows = [] }
    function add(k,v) { rows.append([k,v]); return this }
}
function keepOld(n) {
    local list = Pairs()
    list.add("left", 7)
    local saved = list.rows[0]
    local same = list.rows.clear()
    list.add("new", n).add("second", n+1)
    local current = same[0]
    saved[1] += 3
    current[1] *= 2
    return current[1] + saved[1] + saved[0].len() + list.rows[1][1] + same.len()
}
function indexed(k) {
    local rows = Pairs()
    rows.add("x", 71)
    local pair = rows.rows[0]
    return pair[k]
}
function lookup(key, n) {
    local fields = {a = [7, 5], b = [11, 17]}
    local get = function(s) {
        if (s in fields) return clone fields[s]
        return [0, 9]
    }
    fields.a = [7, n + 1]
    local first = get(key)
    local alias = first
    alias[1] += 4
    local second = get(key)
    return first[1] * 100 + second[1] + fields.a[1]
}
function nestedClone() {
    local fields = {a = [0, [7]]}
    local get = function(s) { return clone fields[s] }
    local copy = get("a")
    copy[1][0] += 2
    return fields.a[1][0]
}

for (local n = 1; n < 12; ++n) {
    check(tokenScore(127, n*10) == n*5, "lookup mutations and rejected bytes")
    check(tokenScore(99, 3) == 1, "short-circuit before a missing entry")
    check(rebound() == 2 && escaped()("a") && invalidType() == 0, "capture identity")
    check(packetValue(1, 3) == 0x6100ff + 257, "cursor and unsigned bytes")
    check(keepOld(n) == n*3+17, "cleared rows retain old aliases")
    check(indexed(0) == "x" && indexed(1) == 71, "dynamic index")
    check(lookup("a", n) == (n+5)*100 + 2*(n+1), "fresh copy")
    check(lookup("missing", n) == 1309 + n+1, "missing key")
    check(nestedClone() == 9, "shallow clone")
}
fails(function() { tokenScore(99, 4) })
fails(function() { indexed(2) })
fails(function() { packetValue(0, 1) })
fails(function() { packetValue(1, 4) }, "short packet")
fails(function() { packetValue(1, -1) }, "short packet")
check(packetValue(1, 2) == 0x6101, "re-entry after failure")
print("test_jit_private_protocol.nut passed\n")
