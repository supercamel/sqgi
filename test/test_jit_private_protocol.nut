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
// Length-only loops borrow the live fields on each entry. Changing either
// array must invalidate assumptions even when the closure stays the same.
local keys = ["id", "too-long", "x"], values = ["a\0b", "", "longer"]
function boundedBytes(n, limit) {
    local sum = 0
    for (local i = 0; i < n; i++) {
        local key = keys[i % 3], value = values[i % 3]
        if (key.len() > limit || value.len() > limit) continue
        sum += key.len() + value.len()
    }
    return sum
}
local countBytes = [boundedBytes]
for (local i = 1; i <= 12; i++)
    check(countBytes[0](i * 3 + 1, 3) == (i + 1) * 5, "partial batch and embedded zero")
check(boundedBytes(3, 8) == 20 && boundedBytes(0, 3) == 0, "inclusive bound and empty loop")
keys[0] = ""
values = ["x", null, "yz"]
check(boundedBytes(3, 3) == 4, "replay skips null behind short circuit")
fails(function() { boundedBytes(3, 8) })
values[1] = [1, 2]
check(boundedBytes(3, 8) == 14, "array length after string warmup")
values = ["x"]
fails(function() { boundedBytes(3, 3) })
values = ["x", "", "yz"]
check(boundedBytes(6, 3) == 8, "recover after bounds error")

local labels = ["a", "omit", "b"], entries = ["a\0b", "x", "cc"]
function recordBytes(n) {
    local sum = 0
    for (local i = 0; i < n; ++i) {
        local k = i % 3
        local field = {name = labels[k], value = entries[k], index = k}
        if (field.name == "omit") continue
        sum += field.value.len() + field.index
    }
    return sum
}
for (local i = 1; i <= 12; i++)
    check(recordBytes(i * 3) == 7 * i, "record with borrowed text")
labels[1] = "include"
entries = ["", "wxyz", "bb"]
check(recordBytes(3) == 9, "record reads fresh capture")
entries[1] = [1]
check(recordBytes(3) == 6, "record with changed field type replays")
entries[1] = null
fails(function() { recordBytes(3) })
entries = ["a", "b", "c"]
check(recordBytes(3) == 6, "recover after invalid field")
function savedSlice(input, n) {
    local field = {value = input.slice(0, 2), index = 0}
    local alias = field
    for (local i = 0; i < n; ++i) {
        field = {value = input.slice(2), index = i}
    }
    return alias.value.len() + field.value.len() + field.index
}
for (local i = 1; i <= 10; ++i)
    check(savedSlice("abcdefg", i) == i + 6, "scratch slice survives later records")

// A pre/post update may reuse the receiver or key register. Check both
// the returned value and the write through another alias.
function updateCounters(initial) {
    local state = {active = initial, total = 0}
    local alias = state
    local a = alias.active++
    local b = ++state.active
    local c = alias.active--
    local d = --state.active
    ++state.total
    return (a == initial && b == initial + 2 && c == b && d == initial &&
            alias.active == initial && alias.total == 1) ? 1 : 0
}
function conditionalCounter(create) {
    local state = {other = 5}
    if (create) state.active <- 1
    return ++state.active
}
for (local i = 0; i < 12; i++) {
    check(updateCounters(i - 5) == 1, "pre and post record increments")
    check(conditionalCounter(true) == 2, "present counter")
}
fails(function() { conditionalCounter(false) })
check(conditionalCounter(true) == 2, "counter after missing field")
check(updateCounters(9223372036854775807) == 1, "overflow follows integer arithmetic")
check(updateCounters(1.5) == 1, "non-integer counter replays")

// Read a changing string array, a captured set and an argument table.
// The per-group table may be recycled only after its final observable use.
local names = ["a", "bb", "c\0d", "bb"]
local skip = {a = false}
function filterFields(n, options) {
    local sum = 0, seen = {}
    for (local i = 0; i < n; ++i) {
        if ((i & 3) == 0) seen = {}
        local key = names[(i + options.offset) & 3]
        if (key in skip || key in seen) continue
        seen[key] <- true
        sum += key.len()
    }
    return sum
}
local cases = [filterFields], settings = {offset = 0}
for (local n = 1; n <= 16; ++n) {
    check(cases[0](n*4, settings) == n*5, "duplicates and embedded zero")
}
check(cases[0](280000, settings) == 350000, "more groups than arena table IDs")
settings.offset = 1
check(cases[0](1, settings) == 2, "re-read projected field")
names[1] = "b" + "b"
skip["c\0d"] <- null
check(filterFields(4, settings) == 2, "equal bytes and present null")
delete skip.a
skip.setdelegate({bb = true})
check(filterFields(4, settings) == 3, "membership ignores delegates")
names = ["aaaa", "e", "f", "g"]
skip = {g = true}
check(cases[0](4, settings) == 6, "replace both captured objects")
local fallback = {}
fallback.setdelegate({offset = 3})
check(cases[0](1, fallback) == 0, "inherited argument field")
names[1] = [7, 9]
check(filterFields(4, settings) == 7, "non-string entry replays")
names = ["a"]
fails(function() { filterFields(4, settings) })
names = array(4097, "aaa")
check(filterFields(4, settings) == 3, "oversized projection replays")
names = ["a", "b", "c", "d"]
skip = {}
check(cases[0](4, settings) == 4, "recovery after fallback")

function buildFilter(keys, omit) {
    return function(n) {
        local sum = 0, seen = {}
        for (local i = 0; i < n; ++i) {
            local key = keys[i & 1]
            if (key in omit || key in seen) continue
            seen[key] <- true
            sum += key.len()
        }
        return sum
    }
}
local firstFilter = buildFilter(["a", "bb"], {bb = true})
local secondFilter = buildFilter(["five5", "four"], {})
for (local i = 0; i < 12; ++i)
    check(firstFilter(8) == 1 && secondFilter(8) == 9, "same prototype with different captures")

// A callback can be replaced independently of the table it closes over.
// The array dispatch copies this into the otherwise unused receiver slot.
local columns = ["a", "b", "c\0d", "absent"]
local codes = {a = 0, b = null, ["c\0d"] = 7}
local lookup = function(key) { return key in codes ? codes[key] : null }
function sumCodes(n, data) {
    local total = 0
    for (local i = 0; i < n; ++i) {
        local value = lookup(columns[(i + data.offset) & 3])
        if (value != null) total += value
    }
    return total
}
local readers = [sumCodes], start = {offset = 0}
for (local i = 0; i < 16; ++i)
    check(readers[0](41, start) == 70, "nullable integer lookup")
codes.setdelegate({absent = 42})
check(readers[0](4, start) == 7, "membership ignores inherited properties")
codes.a = 5
delete codes["c\0d"]
check(readers[0](4, start) == 5, "changed membership")
codes = {a = 1, b = -1}
check(readers[0](4, start) == 0, "integer -1 must not become null")
codes.b = -2
check(readers[0](4, start) == -1, "integer -2 must not become null")
codes.b = 1.5
check(readers[0](4, start) == 2.5, "mixed numeric replay")
codes.a = 9223372036854775807
check(readers[0](1, start) == codes.a, "lookup encoding overflow")
local initialLookup = lookup
local function makeLookup(row) {
    return function(key) { return key in row ? row[key] : null }
}
lookup = makeLookup({a = 4})
check(readers[0](4, start) == 4, "new helper with the same behavior")
lookup = makeLookup({b = 13})
check(readers[0](4, start) == 13, "different closure with the same prototype")
local invocations = 0
lookup = function(key) { ++invocations; return this == readers ? 3 : 0 }
check(readers[0](4, start) == 12 && invocations == 4, "observable callback and receiver")
lookup = function(key) { return key in codes ? codes[key] : 77 }
start.offset = 3
check(readers[0](1, start) == 77, "different miss arm")
lookup = null
fails(function() { readers[0](1, start) })
lookup = initialLookup
codes = {absent = 11}
collectgarbage()
check(readers[0](1, start) == 11, "lookup after fallback")

// No captures. Calling through an array supplies an unused receiver.
function bindLength(n, data) {
    local total = 0
    for (local i = 0; i < n; ++i) {
        local text = (data.start + i).tostring()
        total += text.len() + 4
    }
    return total
}
local encoders = [bindLength]
for (local i = 0; i < 12; ++i)
    check(encoders[0](4, {start = 998}) == 30, "length prefix at four digits")
check(encoders[0](3, {start = -1}) == 16, "negative, zero and one")
check(encoders[0](1, {start = -9223372036854775807 - 1}) == 24, "minimum integer text")
check(encoders[0](1, {start = 9223372036854775807}) == 23, "maximum integer text")
fails(function() { encoders[0](1, {}) })
check(encoders[0](1, {start = 9}) == 5, "recovery after missing input")
local function checkDecimal(id, expected) {
    local text = id.tostring()
    return text == expected
}
for (local i = -10; i <= 1010; ++i)
    check(checkDecimal(i, format("%d", i)), "decimal content")
// Exercise every decimal pair, including zeroes in the middle and at the
// end. Compare bytes as well as lengths across signed 64-bit boundaries.
foreach (offset in [0, 1000, 10000000000000000, 9223372036854775700]) {
    for (local i = 0; i < 100; ++i) {
        local n = offset + i
        check(checkDecimal(n, n.tostring()) && checkDecimal(-n, (-n).tostring()), "decimal pairs")
    }
}
check(checkDecimal(-9223372036854775807 - 1, "-9223372036854775808"), "minimum decimal")
check(checkDecimal(9223372036854775807, "9223372036854775807"), "maximum decimal")

local block = "a\r\nb\0c\r\n\r\n", separator = "\r\n"
function splitBatch(n, limit, index, first) {
    local lines = null, total = 0
    for (local i = 0; i < n; i++) {
        if (i % 4 == first) lines = block.split(separator, limit)
        total += lines[index].len()
    }
    return total
}
local batches = [splitBatch]
function splitCount(limit) {
    local entries = block.split(separator, limit)
    return entries.len()
}
local countsByLimit = [splitCount]
for (local i = 0; i < 12; ++i)
    check(countsByLimit[0](2) == 2 && countsByLimit[0](0) == 4, "single split without a loop")
for (local i = 0; i < 12; ++i)
    check(batches[0](17, 4, 1, 0) == 51, "split on an ignored array receiver")
check(splitBatch(5, 1, 0, 0) == 50, "one token retains the source")
check(splitBatch(5, 2, 1, 0) == 35, "bounded split retains suffix")
check(splitBatch(5, 0, 3, 0) == 0, "trailing empty field")
check(splitBatch(5, -1, 2, 0) == 0, "adjacent delimiters")
check(splitBatch(5, 9223372036854775807, 1, 0) == 15, "huge token bound")
fails(function() { splitBatch(4, 2, 2, 0) })
fails(function() { splitBatch(4, 2, -1, 0) })
fails(function() { splitBatch(4, 2, 0, 1) })
separator = "\0"
check(splitBatch(2, 2, 1, 0) == 10, "binary separator")
separator = ""
check(countsByLimit[0](0) == 10, "current separator without a loop")
check(splitBatch(2, 2, 1, 0) == 18, "empty separator keeps remainder")
block = ""
check(countsByLimit[0](0) == 0 && countsByLimit[0](1) == 1, "empty split count")
check(splitBatch(2, 1, 0, 0) == 0, "empty source with limit one")
fails(function() { splitBatch(2, 0, 0, 0) })
block = {split = function(sep, limit) { return ["custom"] }}
check(splitBatch(4, 2, 0, 0) == 24, "changed receiver")
block = "first:second"
separator = ":"
collectgarbage()
check(splitBatch(5, 2, 1, 0) == 30, "updated captures after replay")

// Split arrays retain the original bytes even after another split.
// Weight the position and value to catch stale cursors and stride errors.
local partsSource = "a\r\nb\0c\r\n\r\n", partsSeparator = "\r\n"
function walkParts(limit) {
    local total = 0
    foreach (index, value in partsSource.split(partsSeparator, limit)) {
        total += (index + 1) * (value.len() + 1)
    }
    return total
}
local walkers = [walkParts]
for (local i = 0; i < 16; ++i)
    check(walkers[0](0) == 17, "binary and empty fields in order")
check(walkParts(1) == 11 && walkParts(2) == 18, "bounded suffix")
partsSource = ""
check(walkParts(0) == 1, "empty source with nonempty delimiter")
partsSeparator = ""
check(walkParts(0) == 0 && walkParts(1) == 1, "empty foreach")
partsSource = "xy\0"
check(walkParts(0) == 12, "empty separator iterates bytes")
partsSource = {split = function(separator, limit) { return ["abc", "x"] }}
check(walkParts(0) == 8, "custom split receiver after compilation")
partsSeparator = ":"
partsSource = "alpha::c:"
collectgarbage()
check(walkParts(0) == 18, "rebound captures after collection")

function nestedParts(text) {
    local sum = 0
    foreach (i, line in text.split(";")) {
        if (!line.len()) continue
        foreach (j, value in line.split(":"))
            sum += (i + 1) * (j + 1) * value.len()
        sum += line.len()
    }
    return sum
}
for (local i = 0; i < 16; ++i)
    check(nestedParts("a:bc;;d:e") == 21, "outer view survives nested iteration")
function conditionalParts(skip) {
    local entries = null, sum = 0
    if (!skip) entries = partsSource.split(":")
    foreach (value in entries) sum += value.len()
    return sum
}
for (local i = 0; i < 16; ++i)
    check(conditionalParts(false) == 6, "conditional split")
fails(function() { conditionalParts(true) })

// A captured array is borrowed anew on each call. Weak entries and large
// arrays must still follow the ordinary VM iteration rules on replay.
local capturedLines = ["a", "bb"]
function walkCaptured() {
    local sum = 0
    foreach (i, line in capturedLines) sum += (i + 1) * line.len()
    return sum
}
for (local i = 0; i < 16; ++i)
    check(walkCaptured() == 5, "captured string array")
capturedLines.clear()
check(walkCaptured() == 0, "empty captured array")
capturedLines = array(4097, "ab")
check(walkCaptured() == 4097 * 4098, "oversized captured array")
local lineOwner = {len = function() { return 42 }}
capturedLines = ["a", lineOwner.weakref()]
check(walkCaptured() == 85, "live weak entry")
lineOwner = null
collectgarbage()
fails(function() { walkCaptured() })
capturedLines = ["xyz"]
check(walkCaptured() == 3, "rebound array after replay")

// Each row is borrowed for one call. Do not bake in a length, a leaf
// pointer, or the identity of a subarray shared by two different rows.
local row = ["a", "x\x00y"], groups = [[row, row], [], [["b", "yy"]]]
function pairBytes(group) {
    local total = 0
    foreach (i, pair in groups[group]) {
        if (pair[0] == "reject") throw "rejected field"
        total += (i+1) * (pair[0].len() + pair[1].len())
    }
    return total
}
for (local i = 0; i < 16; ++i)
    check(pairBytes(0) == 12 && pairBytes(1) == 0 && pairBytes(2) == 3, "ragged groups")
row[1] = ""
check(pairBytes(0) == 3, "changed aliased row")
groups[0][1] = ["reject", "after the first row"]
fails(function() { pairBytes(0) }, "rejected field")
groups[0][1] = ["missing"]
fails(function() { pairBytes(0) })
fails(function() { pairBytes(-1) })
fails(function() { pairBytes(3) })
local calls = 0, owner = {len = function() { ++calls; return 5 }}
groups[0][1] = ["b", owner.weakref()]
check(pairBytes(0) == 13 && calls == 1, "weak leaf replays exactly once")
owner = null
collectgarbage()
fails(function() { pairBytes(0) })
groups = [[row], "wrong shape"]
check(pairBytes(0) == 1, "mixed siblings")
groups[1] = groups
check(pairBytes(0) == 1, "cyclic sibling")
groups[1] = array(4096, [])
check(pairBytes(0) == 1, "empty rows count toward the projection limit")
groups = [[["new", "value"]]]
collectgarbage()
check(pairBytes(0) == 8, "rebound nested input")

local fields = [["a", "v"], ["hide", "a"]]
function visibleBytes() {
    local hidden = null, size = 0
    foreach (pair in fields) if (pair[0] == "hide") hidden = pair[1]
    foreach (pair in fields) if (hidden != pair[0]) size += pair[1].len()
    return size
}
for (local i = 0; i < 16; ++i)
    check(visibleBytes() == 1, "optional field present")
fields.pop()
check(visibleBytes() == 1, "optional field absent")
fields.append(["", "second"])
check(visibleBytes() == 7, "empty string differs from a missing view")
fields.append(["hide", ""])
check(visibleBytes() == 1, "empty string matches an empty view")
function readOptional() {
    local value = null
    foreach (pair in fields) if (pair[0] == "hide") value = pair[1]
    return value.len()
}
check(readOptional() == 0, "present string delegate")
fields.pop()
fails(function() { readOptional() })
function joinedRow() { return fields[0].join(":").len() }
check(joinedRow() == 3, "join only the leaf row")
function joinedRows() { return fields.join(":").len() }
check(joinedRows() == fields[0].tostring().len() + fields[1].tostring().len() + 1,
    "joining rows uses VM tostring")
function matchingField(key) {
    local selected = null
    foreach (pair in fields) {
        if (pair[0] == key) {
            if (selected != null) throw "duplicate"
            selected = pair
        }
    }
    if (null == selected) return -1
    return selected[1].len()
}
for (local i = 0; i < 12; ++i) {
    check(matchingField("a") == 1 && matchingField("") == 6, "saved row")
    check(matchingField("b") == -1, "missing row")
}
fields.append(["a", "other"])
fails(function() { matchingField("a") }, "duplicate")

local buffers = ["first:1", "longer:2"]
function previousSplit(n) {
    local lines = buffers[0].split(":"), sum = 0
    for (local i = 1; i < n; ++i) {
        local saved = lines[0]
        lines = buffers[i & 1].split(":")
        sum += saved.len()
    }
    return sum
}
for (local i = 0; i < 12; ++i)
    check(previousSplit(101) == 550, "older fields survive later splits")

function keepPrevious(n) {
    local current = {}, older = {}, total = 0
    for (local i = 0; i < n; ++i) {
        older = current
        current = {}
        current[i] <- i
        if (i > 0) total += older[i-1]
    }
    return total
}
for (local n = 2; n <= 32; ++n)
    check(keepPrevious(n) == (n-1)*(n-2)/2, "old table is still live")

// Caller-owned arrays must be revalidated even when the same closure,
// receiver and container identities are used by the next call.
local function sameRows(rows, start, pattern) {
    if (rows.len() - start < pattern.len()) return false
    foreach (i, expected in pattern) {
        local row = rows[start+i]
        if (typeof row != "array" || row.len() != 2 ||
            row[0] != expected[0] || row[1] != expected[1]) return false
    }
    return true
}
local checks = {matches = sameRows}
local sample = [["a", "b"], ["x", "y"]], pattern = [["x", "y"]]
for (local i = 0; i < 16; ++i) {
    check(checks.matches(sample, 1, pattern), "module call")
    check(!checks.matches(sample, 0, pattern), "different first row")
}
check(checks.matches(sample, 0, sample), "aliased parameters")
check(checks.matches([], 0, []) && !checks.matches([], 0, pattern), "empty input")
check(!checks.matches(sample, 2, pattern), "missing suffix")
sample[1][1] = "y\x00"
check(!checks.matches(sample, 1, pattern), "embedded zero")
sample[1].pop()
check(!checks.matches(sample, 1, pattern), "short row")
sample[1] = pattern[0]
local longRows = array(75, pattern[0])
check(checks.matches(longRows, 0, longRows), "dynamic view storage")
local weakRows = [pattern[0].weakref()]
check(checks.matches(weakRows, 0, pattern), "weak row")
local cycle = []
cycle.append(cycle)
check(!checks.matches(cycle, 0, pattern), "cyclic row")
cycle.clear()
local kindCalls = 0
class CustomField {
    function _typeof() { ++kindCalls; return "custom" }
}
check(!checks.matches([CustomField()], 0, pattern) && kindCalls == 1, "observable typeof")
fails(function() { checks.matches(sample, -1, pattern) })
fails(function() { checks.matches(sample, 0, [[]]) })

local verifyText = function(s) {
    if (typeof s != "string") return false
    foreach (c in s) if ((c < 32 && c != 9) || c > 126) return false
    return true
}
local function validLines(lines, limit) {
    if (!lines.len()) return 400
    local size = 2
    foreach (line in lines) {
        size += line.len() + 2
        if (size > limit) return 431
        if (!verifyText(line)) return 400
    }
    return 0
}
class Validator { validate = validLines }
local validator = Validator()
for (local i = 0; i < 16; ++i) {
    check(validator.validate(["\t ~", ""], 9) == 0, "exact length")
    check(validator.validate(["ab\x00"], 6) == 431, "limit before byte scan")
    check(validator.validate(["ab\x00"], 7) == 400, "NUL at end")
}
check(validator.validate([], 42) == 400, "empty line list")
for (local c = 0; c < 256; ++c) {
    local expected = (c == 9 || (c >= 32 && c <= 126)) ? 0 : 400
    check(validator.validate([c.tochar()], 5) == expected, "byte " + c)
}
local many = array(4096, "a")
check(validator.validate(many, 12290) == 0, "projection limit")
many.append("b")
check(validator.validate(many, 12290) == 431, "replay oversized input")
local savedPredicate = verifyText
verifyText = function(s) {
    foreach (c in s) if (c == 97) return false
    return true
}
check(validator.validate(["a"], 5) == 400, "changed predicate")
local observed = []
verifyText = function(s) {
    observed.append(s)
    if (s == "stop") throw "stop"
    return true
}
fails(function() { validator.validate(["one", "stop", "after"], 100) }, "stop")
check(observed.len() == 2 && observed[0] == "one" && observed[1] == "stop", "replay once")
verifyText = savedPredicate
collectgarbage()
check(validator.validate(["a"], 5) == 0, "restore predicate after GC")

// Argument 1 and capture 1 are distinct. Replacing a captured input must
// not reinterpret an argument as the new input, or vice versa.
local prefix = "P", suffixes = ["end"]
local function totalBytes(lines) {
    local n = prefix.len()
    foreach (line in lines) n += line.len()
    foreach (line in suffixes) n += line.len()
    return n
}
for (local i = 0; i < 12; ++i) check(totalBytes(["a", "bb"]) == 7, "mixed inputs")
suffixes = ["rebound", ""]
check(totalBytes(["a"]) == 9 && totalBytes(suffixes) == 15, "rebound and aliased input")
local function receiverBytes(lines) {
    local owner = this, sum = 0
    foreach (line in lines) sum += owner.weight * line.len()
    return sum
}
local left = {weight = 2, count = receiverBytes}, right = {weight = 3, count = receiverBytes}
for (local i = 0; i < 16; ++i)
    check(left.count(["ab"]) == 4 && right.count(["ab"]) == 6, "receiver alias")
local function changeRows(rows) {
    foreach (row in rows) row[0] += "!"
    return rows.len()
}
local mutated = [["v"]]
check(changeRows(mutated) == 1 && mutated[0][0] == "v!", "caller mutation exactly once")

// String.find stops at NUL after the starting offset. Search windows must
// consider a delimiter that straddles a boundary without reading past a slice.
local frameDelimiter = "\r\n\r\n"
local function frameEnd(parts, offset) {
    if (!parts.len()) return 0
    local total = 0
    foreach (part in parts) {
        local end = part.find(frameDelimiter, offset)
        if (end != null) total += end + 1
    }
    return total
}
local padding = "a"
for (local i = 0; i < 12; ++i) padding += padding
foreach (pos in [0, 1, 1020, 1021, 1022, 1023, 1024, 1025, 2047, 2048, 3072]) {
    local before = "\x00." + padding.slice(0, pos)
    local whole = before + frameDelimiter
    check(frameEnd([whole], 2) == pos + 3, "delimiter across window " + pos)
    check(frameEnd([whole], 0) == 0, "NUL before offset " + pos)
    check(frameEnd([whole.slice(0, -1)], 2) == 0, "short delimiter " + pos)
    check(frameEnd([before + "\x00" + frameDelimiter], 2) == 0, "NUL before match " + pos)
    check(frameEnd([whole + "\x00" + whole], 2) == pos + 3, "NUL after match " + pos)
}
frameDelimiter = "ab\x00unused"
check(frameEnd(["aab", "ab", "a\x00b"], 0) == 3, "NUL in needle")
frameDelimiter = "a\x00b"
check(frameEnd(["ba", "a"], 0) == 3, "one byte before NUL")
frameDelimiter = "aaab"
check(frameEnd([padding + "b"], 0) == padding.len() - 2, "overlapping candidates")
frameDelimiter = padding + "xyz"
check(frameEnd([padding + frameDelimiter], 0) == padding.len() + 1, "long delimiter")

// Every key here can be a temporary view. Exercise more groups than the
// arena's table limit, mixed case, equal keys and embedded zero bytes.
// Keep every invocation above the limit so a shorter call cannot satisfy
// the native execution check after the first invocation falls back.
local watched = ["A\0x", "a\0X", "A\0y", "Vary"]
function missingFields(n) {
    local total = 0
    for (local i = 0; i < n; ++i) {
        local present = {}
        foreach (name in watched) present[name.tolower()] <- true
        if ("a\0x" in present) ++total
        if ("a\0y" in present) total += 2
        if ("vary" in present) total += 4
        if ("a" in present) total += 8
    }
    return total
}
check(missingFields(66000) == 462000, "recycle computed keys past the table limit")
watched = ["a", "a", "vary"]
check(missingFields(66000) == 792000, "re-read captured keys")
watched = []
check(missingFields(66000) == 0, "empty input after nonempty input")

// Deletions leave links to saved keys. Build several pages, grow the
// table and reuse both pages without retaining a stale free-list link.
local largeKeys = []
for (local i = 0; i < 160; ++i) largeKeys.append("Header-Number-" + i)
function rotateKeys(n) {
    local total = 0
    for (local i = 0; i < n; ++i) {
        local present = {}
        foreach (name in largeKeys) present[name.tolower()] <- i
        local first = largeKeys[i & 1].tolower()
        delete present[first]
        total += present["header-number-159"]
        if (!(first in present)) ++total
    }
    return total
}
check(rotateKeys(24) == 300, "clear recycled key links")

// A live alias in a register or a separate table with saved keys must
// survive the next allocation. Check both values after new insertions.
local tracked = ["Name", "Date", "Vary", "Age"]
function liveHeaders(n) {
    local last = null, total = 0
    for (local i = 0; i < n; ++i) {
        local current = {}
        current[tracked[i & 3].tolower()] <- i
        if (i) total += last[tracked[(i-1) & 3].tolower()]
        last = current
    }
    return total
}
function otherHeaders(n) {
    local persistent = {}, total = 0
    persistent[tracked[0].tolower()] <- 10
    for (local i = 0; i < n; ++i) {
        local current = {}
        current[tracked[i & 3].tolower()] <- i
        total += persistent["name"]
    }
    return total
}
for (local n = 2; n <= 24; ++n) {
    check(liveHeaders(n) == (n-1)*(n-2)/2, "live table from the previous iteration")
    check(otherHeaders(n) == 10*n, "independent table key lifetime")
}

// Captured table factories and captured fields must be checked again on
// every invocation, including closures sharing a single caller prototype.
local function makePlan(options, allowed) {
    return {options=options, allowed=allowed, origin=null, headers=[]}
}
local function makeBudget(factory, config) {
    local function budget(n, data) {
        local sum = 0
        for (local i = 0; i < n; ++i) {
            local plan = factory(config, (i & 1) == 0)
            plan.bytes <- config.bytes
            plan.timeout <- data.bytes
            if (plan.allowed) sum += plan.bytes
            else sum += plan.timeout
        }
        return sum
    }
    return budget
}
local limits = {bytes=17}
local allowance = makeBudget(makePlan, limits)
local budgetArg = {bytes=3}
for (local i = 0; i < 6; ++i) check(allowance(7,budgetArg) == 77, "captured and argument fields")
limits.bytes = 23
check(allowance(7,budgetArg) == 101, "updated captured value")
check(makeBudget(makePlan, {bytes=7})(7,budgetArg) == 37, "shared prototype new capture")
local replacements = 0
local swapped = makeBudget(function(options, allowed) {
    ++replacements
    return {allowed=!allowed}
}, limits)
check(swapped(7,budgetArg) == 81 && replacements == 7, "replaced constructor runs once per call")
limits.bytes = 2.5
check(allowance(7,budgetArg) == 19, "numeric type change")
delete limits.bytes
check(allowance(0,budgetArg) == 0, "unused missing field")
fails(function() { allowance(1,budgetArg) })
limits.bytes <- 31
check(allowance(5,budgetArg) == 99, "restored captured field")
local inherited = {}.setdelegate({bytes=11})
check(makeBudget(makePlan,inherited)(3,budgetArg) == 25, "delegate after projection miss")

local function aliasPlan(n) {
    local total = 0
    for (local i = 0; i < n; ++i) {
        local plan = makePlan(limits, true)
        local alias = plan
        alias.allowed = false
        if (plan.allowed) total += 1
    }
    return total
}
local function conditionalSlot(n) {
    local total = 0
    for (local i = 0; i < n; ++i) {
        local plan = makePlan(limits, true)
        if (i > 0) plan.optional <- 1
        total += plan.optional
    }
    return total
}
local function escapedPlans(n) {
    local rows = []
    for (local i = 0; i < n; ++i) rows.append(makePlan(limits, true))
    return rows
}
for (local i = 0; i < 4; ++i) {
    check(aliasPlan(8) == 0, "record write through alias")
    fails(function() { conditionalSlot(3) })
    local rows = escapedPlans(2)
    rows[0].headers.append("a")
    check(rows[1].headers.len() == 0 && rows[0] != rows[1], "escaping record identity")
}

// Global split omits a trailing field and stops at the first NUL.
// A string of separators fills every available slot when skip is false.
local splitInputs = [",,,,", "a,,b,\x00c", "x", ""]
function directSplit(s) {
    local parts = split(s, ",")
    return parts.len()*100 + parts.join(":").len()
}
function splitScore(index, skip) {
    local parts = split(splitInputs[index], ",", skip)
    return parts.len()*100 + parts.join(":").len()
}
for (local j = 0; j < 4; ++j) {
    check(directSplit(splitInputs[0]) == 403 && directSplit(splitInputs[1]) == 304 &&
          directSplit("") == 0, "direct string argument views")
    check(splitScore(0, false) == 403 && splitScore(0, true) == 0, "all separators")
    check(splitScore(1, false) == 304 && splitScore(1, true) == 203,
          "global split stops at NUL")
    check(splitScore(2, false) == 101 && splitScore(3, false) == 0, "no separator")
}

// Borrow only the fields read by this loop. Re-check the entire input
// at entry, even if the first row and its layout have not changed.
local openRow = { method = "GET", headers = {} }
local requestRows = [openRow, { headers = {cookie = ""}, method = "GET" }]
function countPublic(n) {
    local total = 0
    for (local i = 0; i < n; ++i) {
        local row = requestRows[i], h = row.headers
        if (row.method == "GET" && !("cookie" in h)) ++total
    }
    return total
}
for (local i = 0; i < 40; ++i) check(countPublic(2) == 1, "empty cookie is present")
local secondRow = requestRows[1]
secondRow.headers = {}.setdelegate({cookie = "inherited"})
check(countPublic(2) == 2, "membership ignores inherited credentials")
secondRow.headers.cookie <- null
check(countPublic(2) == 1, "null value is still present")
delete secondRow.headers.cookie
secondRow.method = "GET\0suffix"
check(countPublic(2) == 1, "compare entire method")
secondRow.method = "GET"
for (local k = 0; k < 64; ++k) secondRow[k] <- k
check(countPublic(2) == 2, "read fields after table growth")
requestRows[1] = openRow
openRow.headers.cookie <- false
check(countPublic(2) == 0, "aliased rows see new fields")
delete openRow.headers.cookie
// Each row needs one descriptor, two fields and one string view.
requestRows = array(1024, openRow)
check(countPublic(1024) == 1024, "projection at input limit")
requestRows.append({method = "GET", headers = {cookie = ""}})
check(countPublic(1025) == 1024, "projection above input limit")
local inheritedReads = 0
requestRows = [openRow, {method = "GET"}.setdelegate({
    _get = function(name) {
        if (name != "headers") throw "unexpected field"
        ++inheritedReads
        return {}
    }
})]
check(countPublic(1) == 1 && inheritedReads == 0, "skip unused row on replay")
check(countPublic(2) == 2 && inheritedReads == 1, "run delegated read exactly once")
requestRows[1] = {method = "GET"}.setdelegate({headers = {cookie = "value"}})
check(countPublic(2) == 1, "inherited field replays ordinary lookup")
requestRows[1] = {method = "GET", headers = openRow.headers.weakref()}
check(countPublic(2) == 2, "weak field")
requestRows[1] = secondRow.weakref()
check(countPublic(2) == 2, "weak row")
requestRows[1] = {headers = {}}
check(countPublic(1) == 1, "unread missing field")
fails(@() countPublic(2))
requestRows[1] = null
fails(@() countPublic(2))
requestRows = []
check(countPublic(0) == 0, "empty capture")
fails(@() countPublic(1))
requestRows = [secondRow, openRow]
for (local i = 0; i < 300; ++i)
    check(countPublic(2) == 2, "return to checked rows after replay")
fails(@() countPublic(3))

print("test_jit_private_protocol.nut passed\n")
