// Test short-circuit results as both conditions and ordinary values.
local cases = [null, false, 0, 0.0, -0.0, true, 1, -1, -0.001, "", "\0", {}, []]
local count = 0
function pick(a,b,c,d) { return (a && b) || (c && d) }
function select(a,b,c,d) {
    if ((a && b) || (c && d)) return true
    return false
}
foreach (i,a in cases) foreach (j,b in cases) foreach (k,c in cases) foreach (m,d in cases) {
    local left = i < 5 ? i : j
    local right = k < 5 ? k : m
    local expected = left >= 5 ? left : right
    local actual = pick(a,b,c,d)
    assert(typeof actual == typeof cases[expected] && actual == cases[expected])
    assert(select(a,b,c,d) == (expected >= 5))
    ++count
}
assert(count == 28561)

// Jump into different suffixes of a short-circuit expression, including
// calls that change an outer, throw and reenter the interpreter.
local calls = 0
local visit = function(x) {
    ++calls
    if (x == 7) throw x
    return x
}
local outer = function(n) {
    if (visit(n) && visit(n-1) && visit(n-2) && visit(n-3) && visit(n-4)) return true
    return false
}
for (local n=0; n<=6; ++n) {
    calls = 0
    assert(outer(n) == (n>4))
    assert(calls == (n<5?n+1:5))
}
local caught = null
try { outer(7) } catch(e) { caught=e }
assert(caught==7)
assert(outer(6))

// A conditional within a loop is distinct from a test that enters one.
function nested(n, active) {
    local total=0
    while (active && n) {
        --n
        if (!(n & 1)) continue
        local j=7
        do {
            if (j && (j & 1) && (n > 0)) ++total
        } while (--j)
        if(n==3) break
    }
    return total
}
for (local i=0; i<50; ++i) {
    assert(nested(40,true) == 76)
    assert(nested(40,false) == 0)
}
// Literal tests must agree with the general comparison for mixed numbers,
// signed zero and unrelated reference types.
function same(x,y) { return x==y }
foreach (x in [null, true, false, -0.0, 1.0, 3.5, 0, 1, 2147483647, [], {}, "", "1"]) {
    assert((x==null) == same(x,null))
    assert((x!=null) == !same(x,null))
    assert((x==0) == same(x,0))
    assert((x!=1) == !same(x,1))
    assert((x==2147483647) == same(x,2147483647))
}
print("test_branch_dispatch.nut passed\n")
