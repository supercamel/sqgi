// Exercise repeated allocation and destruction in the same shared state.
function makeCycle(i) {
    local a = []
    local t = { values = a, index = i }
    a.append(t)
    return t.weakref()
}

function makeCounter(i) {
    return function() { return ++i }
}

function churn(seed) {
    local t = {}
    local a = []
    assert(t.len() == 0 && t.getdelegate() == null && a.len() == 0)
    t.setdelegate({ inherited = seed })
    for (local i = 0; i < 85; i++) {
        t[i] <- i + seed
        a.append(makeCounter(i))
    }
    for (local i = 0; i < 85; i++) {
        assert(a[i]() == i + 1 && a[i]() == i + 2)
        assert(t[i] == i + seed)
        delete t[i]
    }
    assert(t.len() == 0 && t.inherited == seed)
    a.resize(0)
    a.resize(41)
    foreach (item in a) assert(item == null)

    local prefix = "a\x00z" + seed
    local s = prefix
    for (local i = 0; i < 250; ++i) s += "xyz"
    assert(s.len() == prefix.len() + 750)
    assert(s[1] == 0 && s.slice(0, prefix.len()) == prefix)
    assert(s.slice(-6) == "xyzxyz")
    t[s] <- seed
    assert(t[s.slice(0)] == seed)
    return a.weakref()
}

local old = newthread(makeCycle).call(123)
collectgarbage()
assert(old.ref() == null)
local live = makeCounter(-1)
for (local i = 0; i < 80; ++i) {
    local gone = newthread(churn).call(i)
    local cycle = newthread(makeCycle).call(i)
    collectgarbage()
    assert(old.ref() == null && gone.ref() == null && cycle.ref() == null)
    assert(live() == i)
}
print("block reuse ok\n")
