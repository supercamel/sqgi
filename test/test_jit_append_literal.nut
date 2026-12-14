// Fluent methods must publish one fresh array and return the same receiver.
function check(value, message) { if (!value) throw message }
class Rows {
    entries = null
    constructor() { entries = [] }
    function addRow(k, v) { entries.append([k, v]); return this }
    function duplicate(k, v) { entries.push([v, k, v]); return this }
    function reverse(k, v) { entries.append([v, k]); return v }
    function shifted(k, v) { entries.append([k, v + 1]); return this }
    function defaulted(k, v = 19) { entries.append([k, v]); return this }
}
local a = Rows(), b = Rows()
for (local i = 0; i < 1250; ++i) {
    local target = i % 2 == 0 ? a : b
    if (target.addRow(i, "x\0y").duplicate(i, a) != target) throw "wrong receiver"
}
foreach (index, t in [a, b]) {
    check(t.entries.len() == 1250, "wrong count")
    for (local i = 0; i < t.entries.len(); i += 2) {
        local pair = t.entries[i], triple = t.entries[i + 1]
        check(pair.len() == 2 && pair[0] == i + index && pair[1] == "x\0y", "pair")
        check(triple.len() == 3 && triple[0] == a && triple[1] == i + index && triple[2] == a, "aliases")
    }
}
local previous = a.entries
a.entries = []
local obj = {value = 43}
check(a.addRow(obj, null) == a && a.entries[0][1] == null, "new receiver field")
local ref = obj.weakref()
obj = null
collectgarbage()
check(a.entries[0][0] == ref.ref() && a.entries[0][0].value == 43, "strong capture")
check(previous.len() == 1250 && previous[0] != previous[2], "fresh rows")
local saved = a.addRow.bindenv(b)
local caller = {write = saved}
check(caller.write(7, 8) == b && b.entries[1250][0] == 7, "bound environment")
local seen = []
a.entries = {append = function(x) { seen.append(x); throw "custom" }}
local caught = false
try { a.addRow(17, 18) } catch (e) { caught = e == "custom" }
check(caught && seen.len() == 1 && seen[0][1] == 18, "custom append runs once")
a.entries = null
caught = false
try { a.addRow(19, 20) } catch (e) { caught = true }
check(caught, "missing method")
a.entries = []
check(a.reverse(3, 4) == 4 && a.entries[0][0] == 4, "other return")
check(a.shifted(7, 8) == a && a.entries[1][1] == 9, "computed argument")
check(a.defaulted(5) == a && a.entries[2][1] == 19, "default argument")
print("test_jit_append_literal.nut passed\n")
