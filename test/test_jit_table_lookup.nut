// A captured table can be initialized, replaced, grown or emptied between
// hits. The cold path and the initializer must each run exactly once.
local cache = null, initialized = 0, misses = 0
local init = function() {
    ++initialized
    cache = {pair = [7, {id = 1}], empty = [], nil = null, zero = 0}
}
function copyCached(key) {
    if (cache == null) init()
    if (key in cache) return clone cache[key]
    ++misses
    throw key
}
function readCached(key) {
    if (key in cache) return cache[key]
    ++misses
    return "absent"
}
for (local i = 0; i < 48; ++i) {
    local pair = copyCached("pair")
    assert(pair != cache.pair && pair[0] == 7 && pair[1] == cache.pair[1])
    pair[0] = 9
    assert(readCached("pair")[0] == 7)
    assert(readCached("nil") == null && readCached("zero") == 0)
    assert(copyCached("empty").len() == 0)
}
assert(initialized == 1 && misses == 0)
local saved = cache
cache = null
assert(copyCached("pair")[0] == 7 && initialized == 2 && cache != saved)
local key = "a\0b"
cache[key] <- [11]
for (local i = 0; i < 300; ++i) cache[i] <- [i]
assert(copyCached(key)[0] == 11 && copyCached(257)[0] == 257)
delete cache[key]
local error = null
try { copyCached(key) } catch(e) { error = e }
assert(error == key && misses == 1)
assert(readCached(key) == "absent" && misses == 2)
cache[key] <- [77]
assert(copyCached(key)[0] == 77)
cache = {pair = [23]}
assert(copyCached("pair")[0] == 23)
local bound = copyCached.bindenv(saved)
assert(bound("pair")[0] == 23)

// Clone hooks and weak references keep ordinary Squirrel semantics.
local hooks = 0
local obj = {x = 17}
obj.setdelegate({_cloned = function(src) { ++hooks; this.x = src.x + 1 }})
cache.hooked <- obj
local cloned = copyCached("hooked")
assert(hooks == 1 && obj.x == 17 && cloned.x == 18)
local referent = [13]
cache.weak <- referent.weakref()
assert(readCached("weak") == referent && copyCached("weak")[0] == 13)
referent = null
assert(readCached("weak") == null)
local failed = false
cache.invalid <- 42
try { copyCached("invalid") } catch(e) { failed = true }
assert(failed && misses == 2)
cache = [[51]]
assert(copyCached(0)[0] == 51 && readCached(0) == cache[0])

// Distinct closures share a prototype. Neither a previous outer nor a slot
// borrowed from its previous table may survive between calls.
function makeReader(t) {
    return function(k) {
        if (k in t) return t[k]
        return -1
    }
}
local a = makeReader({x = 1}), b = makeReader({x = 2})
for (local i = 0; i < 48; ++i) assert(a("x") == 1 && b("x") == 2)

// Similar-looking paths that read another table or use a different key.
local other = {x=12,y=13}, source = {x=1,y=2}, side = 0
function another(k) { if (k in source) return other[k]; return null }
function fixed(k) { if (k in source) return source.y; return null }
function before(k) { if (k in source) { ++side; return source[k] } return 0 }
function initOther(k) {
    if (other == null) other = {x=51}
    if (k in source) return source[k]
    return null
}
for (local i=0; i<32; ++i) {
    assert(another("x") == 12 && fixed("x") == 2 && before("x") == 1)
    other = null
    assert(initOther("x") == 1 && other.x == 51)
    other.x = 12
}
assert(side == 32)
// Both sides of an optional lookup are hot. A miss must not trigger
// delegated access, or consume a stale result from a previous table.
local headers = {date = 0, host = false, line = [17], nil = null}
function optionalHeader(k) { return k in headers ? headers[k] : null }
local defaults = 0
function computedDefault(k) { return k in headers ? headers[k] : ++defaults }
function otherSource(k) { return k in headers ? other[k] : null }
headers.setdelegate({inherited=42, _get = function(k) { throw k }})
for (local i = 0; i < 64; ++i) {
    assert(optionalHeader("host") == false && optionalHeader("date") == 0)
    assert(optionalHeader("line") == headers.line && optionalHeader("nil") == null)
    assert(optionalHeader("inherited") == null && optionalHeader(null) == null)
    assert(computedDefault("absent") == i + 1 && computedDefault("date") == 0)
}
assert(defaults == 64)
headers.setdelegate(null)
headers["a\0b"] <- 23
for (local i = 0; i < 256; ++i) headers[i] <- i
assert(optionalHeader(100) == 100 && optionalHeader("a\0b") == 23)
delete headers.date
assert(optionalHeader("date") == null)
headers = {x = 3}
assert(optionalHeader("x") == 3 && optionalHeader("host") == null && otherSource("x") == 12)
local ref = [3]
headers.weak <- ref.weakref()
assert(optionalHeader("weak") == ref)
headers = [9]
assert(optionalHeader(0) == 9 && optionalHeader(1) == null)
print("test_jit_table_lookup.nut passed\n")
