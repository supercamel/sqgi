class Acc {
    hits = 0
    after = 0
    next = null
    empty = null
    constructor() { this.hits = 0; this.after = 0; this.next = null; this.empty = null }
    function step_rec(k) { this.hits = this.hits + k; return this.hits }
}

function oddWeight(a, k) {
    if ((k & 1) != 0) a.hits = a.hits + 1
    return a.hits + k
}
function evenWeight(a, k) {
    if ((k & 1) == 0) a.hits = a.hits + 4
    return a.hits - k
}
function scaleWeight(a, k) { return k + 2 }
function scaleWeight2(a, k) { return k * 3 + 1 }

// Change each callback independently and then both together.
function run_pair(a, cb, factor, n) {
    local sum = 0
    for (local i = 0; i < n; i++) sum = (sum + cb(a, i) * factor(a, i)) & 0x3fffffff
    return sum
}
function test_r01_r02() {
    local a = Acc()
    local out = []
    out.append(run_pair(a, oddWeight, scaleWeight, 64))
    out.append(a.hits)
    out.append(run_pair(a, evenWeight, scaleWeight, 64))
    out.append(a.hits)
    out.append(run_pair(a, evenWeight, scaleWeight2, 64))
    out.append(a.hits)
    out.append(run_pair(a, oddWeight, scaleWeight, 64))
    out.append(a.hits)
    print(format("VALUE R01_R02\t%d,%d,%d,%d,%d,%d,%d,%d\n",
                 out[0], out[1], out[2], out[3], out[4], out[5], out[6], out[7]))
}

// Moved callback before loop.
function run_moved_before(a, cb, n) {
    local f = cb
    local sum = 0
    for (local i = 0; i < n; i++) sum = (sum + f(a, i)) & 0x3fffffff
    return sum
}
function test_r03() {
    local a = Acc()
    local r0 = run_moved_before(a, oddWeight, 64)
    local h0 = a.hits
    local r1 = run_moved_before(a, evenWeight, 64)
    local h1 = a.hits
    local r2 = run_moved_before(a, oddWeight, 64)
    print(format("VALUE R03\t%d,%d,%d,%d,%d,%d\n", r0, h0, r1, h1, r2, a.hits))
}

// Moved callback inside loop.
function run_moved_inside(a, cb, n) {
    local sum = 0
    for (local i = 0; i < n; i++) {
        local f = cb
        sum = (sum + f(a, i)) & 0x3fffffff
    }
    return sum
}
function test_r04() {
    local a = Acc()
    local r0 = run_moved_inside(a, oddWeight, 64)
    local h0 = a.hits
    local r1 = run_moved_inside(a, evenWeight, 64)
    print(format("VALUE R04\t%d,%d,%d,%d\n", r0, h0, r1, a.hits))
}

// Non-parameter local callback selected by condition.
function run_local_selected(a, flag, n) {
    local f = flag ? evenWeight : oddWeight
    local sum = 0
    for (local i = 0; i < n; i++) sum = (sum + f(a, i)) & 0x3fffffff
    return sum
}
function test_r05() {
    local a = Acc()
    local r0 = run_local_selected(a, false, 64)
    local h0 = a.hits
    local r1 = run_local_selected(a, true, 64)
    local h1 = a.hits
    local r2 = run_local_selected(a, false, 64)
    print(format("VALUE R05\t%d,%d,%d,%d,%d,%d\n", r0, h0, r1, h1, r2, a.hits))
}

// Rebind existing constructor on locked allocated class.
class NodeWithCtor {
    v = 0
    extra = 0
    constructor(x) { this.v = x + 1 }
}
class MakerWithCtor {
    last = null
    function make_one(i) {
        local n = NodeWithCtor(i)
        this.last = n
        return n.v
    }
}
function run_make_with_ctor(m, n) {
    local sum = 0
    for (local i = 0; i < n; i++) sum = (sum + m.make_one(i)) & 0x3fffffff
    return sum
}
function test_r06() {
    local m = MakerWithCtor()
    local r0 = run_make_with_ctor(m, 64)
    NodeWithCtor.constructor <- function(x) { this.v = x + 100 }
    local r1 = run_make_with_ctor(m, 64)
    print(format("VALUE R06\t%d,%d,%d\n", r0, r1, m.last.v))
}

// Bind a new constructor onto a locked class that initially had no constructor.
class NodeNoCtor {
    v = 7
}
class MakerNoCtor {
    last = null
    function make_one(i) {
        local n = NodeNoCtor()
        n.v = n.v + i
        this.last = n
        return n.v
    }
}
function run_make_no_ctor(m, n) {
    local sum = 0
    for (local i = 0; i < n; i++) sum = (sum + m.make_one(i)) & 0x3fffffff
    return sum
}
function test_r07() {
    local m = MakerNoCtor()
    local r0 = run_make_no_ctor(m, 64)
    NodeNoCtor.constructor <- function() { this.v = 1000 }
    local r1 = run_make_no_ctor(m, 64)
    print(format("VALUE R07\t%d,%d,%d\n", r0, r1, m.last.v))
}

// Shadowing method and _get metamethod injected on locked receiver class.
class PlainItem {
    v = 3
    constructor(x) { this.v = x + 3 }
}
class MakerShadow {
    last = null
    function make_one(i) {
        local n = PlainItem(i)
        this.last = n
        return n.v
    }
}
class MakerMtGet {
    last = null
    function make_one(i) {
        local n = PlainItem(i)
        this.last = n
        return n.v
    }
}
function run_shadow(m, n) {
    local sum = 0
    for (local i = 0; i < n; i++) sum = (sum + m.make_one(i)) & 0x3fffffff
    return sum
}
function run_mtget(m, n) {
    local sum = 0
    for (local i = 0; i < n; i++) sum = (sum + m.make_one(i)) & 0x3fffffff
    return sum
}
function test_r08() {
    local m1 = MakerShadow()
    local r1a = run_shadow(m1, 64)
    MakerShadow.PlainItem <- function(x) { return { v = x + 500 } }
    local r1b = run_shadow(m1, 10)

    local m2 = MakerMtGet()
    local r2a = run_mtget(m2, 64)
    MakerMtGet._get <- function(k) {
        if (k == "PlainItem") return function(x) { return { v = x + 700 } }
        throw null
    }
    local r2b = run_mtget(m2, 10)
    print(format("VALUE R08\t%d,%d,%d,%d\n", r1a, r1b, r2a, r2b))
}

// Replace static field default on locked allocated class with refcounted array.
class NodeScalarDef {
    v = 0
    tag = 0
    constructor(x) { this.v = x }
}
class MakerScalarDef {
    last = null
    function make_one(i) {
        local n = NodeScalarDef(i)
        this.last = n
        return n.v
    }
}
function run_scalar_def(m, n) {
    local sum = 0
    for (local i = 0; i < n; i++) sum = (sum + m.make_one(i)) & 0x3fffffff
    return sum
}
function test_r09() {
    local m = MakerScalarDef()
    local r0 = run_scalar_def(m, 64)
    NodeScalarDef.newmember("tag", [42], null, true)
    local r1 = run_scalar_def(m, 16)
    local tag0 = m.last.tag[0]
    print(format("VALUE R09\t%d,%d,%d\n", r0, r1, tag0))
}

// Last temporary publication and weakref lifetime across caller scratch slots.
class Holder {
    x = 1
    function get_x() { return this.x }
}
function run_temp_lifetime(a, keep_box, n) {
    local wr = null
    {
        local tmp = Holder()
        wr = tmp.weakref()
        local z = tmp.x
        keep_box.next = tmp
        keep_box.hits = z
    }
    local sum = 0
    for (local i = 0; i < n; i++) {
        sum = (sum + oddWeight(a, i)) & 0x3fffffff
    }
    keep_box.next = null
    local expired = wr.ref() == null ? 1 : 0
    return format("%d,%d", sum, expired)
}
function test_r10() {
    local a = Acc()
    local kb = Acc()
    local r0 = run_temp_lifetime(a, kb, 64)
    local r1 = run_temp_lifetime(a, kb, 64)
    print(format("VALUE R10\t%s\t%s\n", r0, r1))
}

// Shared header mixing RecordLoop and GraphLoop and pre/post side-exits (never replay).
function rec_cb(a, i) { return a.step_rec(i & 7) }
function gr_pre_fail(a, i) {
    local p = (i == 20) ? a.empty : a.next
    local v = p.hits
    a.hits = a.hits + 1
    return v
}
function gr_post_fail(a, i) {
    a.hits = a.hits + 1
    local p = (i == 20) ? a.empty : a.next
    local v = p.hits
    a.after = a.after + 1
    return v
}
function run_mixed_hub(a, cb, n) {
    local sum = 0
    for (local i = 0; i < n; i++) sum = (sum + cb(a, i)) & 0x3fffffff
    return sum
}
function test_r11() {
    local a_rec = Acc()
    local r_rec1 = run_mixed_hub(a_rec, rec_cb, 64)

    local a_pre_w = Acc(); a_pre_w.next = Acc(); a_pre_w.next.hits = 3
    run_mixed_hub(a_pre_w, gr_pre_fail, 10)
    local a_pre = Acc(); a_pre.next = Acc(); a_pre.next.hits = 3
    local e_pre = "none"
    try { run_mixed_hub(a_pre, gr_pre_fail, 25) } catch (e) { e_pre = e }

    local r_rec2 = run_mixed_hub(a_rec, rec_cb, 64)

    local a_post_w = Acc(); a_post_w.next = Acc(); a_post_w.next.hits = 5
    run_mixed_hub(a_post_w, gr_post_fail, 10)
    local a_post = Acc(); a_post.next = Acc(); a_post.next.hits = 5
    local e_post = "none"
    try { run_mixed_hub(a_post, gr_post_fail, 25) } catch (e) { e_post = e }

    local r_rec3 = run_mixed_hub(a_rec, rec_cb, 64)

    print(format("VALUE R11\trec=%d,%d,%d\tpre=(%d,[%s])\tpost=(%d,%d,[%s])\n",
                 r_rec1, r_rec2, r_rec3, a_pre.hits, e_pre, a_post.hits, a_post.after, e_post))
}

test_r01_r02()
test_r03()
test_r04()
test_r05()
test_r06()
test_r07()
test_r08()
test_r09()
test_r10()
test_r11()

// Replacing a nullable parameter changes only the callee's local slot.
class OptionalItem {
    next = null
    value = 13
    visits = 0
    function substitute(item) {
        if (item == null) item = this
        return item.value
    }
    function inspect() {
        local saved = this.next
        local x = this.substitute(saved)
        this.visits = this.visits + 1
        return x + saved.value
    }
}
function examine_items(owner, n) {
    local total = 0
    for (local i = 0; i < n; ++i) total += owner.inspect()
    return total
}
local holder = OptionalItem()
holder.next = OptionalItem()
local first = examine_items(holder, 96)
holder.next = null
local reason = "none"
try { examine_items(holder, 96) } catch (e) { reason = e }
if (holder.visits != 97 || reason == "none") throw "missing null check"
printf("VALUE R12\t%d\t%d\t%s\n", first, holder.visits, reason)

// The same local holds an integer and then an instance. On the null path
// compare the refined value with a second nullable field.
class Reading {
    value = 0
    constructor(v) { this.value = v }
}
class ReadingPair {
    left = null
    right = null
    function score(i) {
        local item = i + 42
        local bias = item + 1
        item = this.left
        if (item == null) {
            if (item == this.right) return bias + 1000
            return bias
        }
        return item.value + bias
    }
    function sample(i) {
        if ((i & 1) == 0) {
            this.left = Reading(i)
            this.right = Reading(i + 1)
        } else {
            this.left = null
            this.right = null
        }
        return this.score(i)
    }
}
function sum_readings(pair, n) {
    local total = 0
    for (local i = 0; i < n; ++i) total += pair.sample(i)
    return total
}
local readings = sum_readings(ReadingPair(), 64)
if (readings != 37760) throw "lost null after reusing a numeric slot"
printf("VALUE R13\t%d\n", readings)
