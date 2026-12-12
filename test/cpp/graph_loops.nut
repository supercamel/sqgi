class TNode {
    k = 0
    v = 0
    hits = 0
    left = null
    right = null
    constructor(k, v) {
        this.k = k
        this.v = v
        this.hits = 0
        this.left = null
        this.right = null
    }
    function find_and_hit(target) {
        local cur = this
        while (cur != null) {
            cur.hits = cur.hits + 1
            if (target == cur.k) return cur.v
            cur = target < cur.k ? cur.left : cur.right
        }
        return -1
    }
}

class DNode {
    k = 0
    v = 0
    prev = null
    next = null
    constructor(k, v) {
        this.k = k
        this.v = v
        this.prev = null
        this.next = null
    }
}

class AltNode {
    k = 0
    v = 0
    prev = null
    next = null
    constructor(k, v) {
        this.k = k
        this.v = v + 1000
        this.prev = null
        this.next = null
    }
}

class RingMap {
    cap = 0
    count = 0
    hits = 0
    after = 0
    head = null
    tail = null
    empty = null
    tbl = null
    constructor(cap) {
        this.cap = cap
        this.count = 0
        this.hits = 0
        this.after = 0
        this.head = null
        this.tail = null
        this.empty = null
        this.tbl = {}
    }
    function unlink(n) {
        if (n.prev != null) n.prev.next = n.next
        else this.head = n.next
        if (n.next != null) n.next.prev = n.prev
        else this.tail = n.prev
        n.prev = null
        n.next = null
    }
    function push_front(n) {
        n.prev = null
        n.next = this.head
        if (this.head != null) this.head.prev = n
        else this.tail = n
        this.head = n
    }
    function put_dead_del(k, v) {
        if (k in this.tbl) {
            local n = this.tbl[k]
            n.v = v
            if (n != this.head) { this.unlink(n); this.push_front(n) }
            return v
        }
        if (this.count == this.cap) {
            local vic = this.tail
            this.unlink(vic)
            delete this.tbl[vic.k]
            this.count = this.count - 1
        }
        local n = DNode(k, v)
        this.push_front(n)
        this.tbl[k] <- n
        this.count = this.count + 1
        return v
    }
    function put_live_del(k, v) {
        if (k in this.tbl) {
            local n = this.tbl[k]
            n.v = v
            return v
        }
        local evicted_v = 0
        if (this.count == this.cap) {
            local vic = this.tail
            this.unlink(vic)
            local removed = delete this.tbl[vic.k]
            evicted_v = removed.v
            this.count = this.count - 1
        }
        local n = DNode(k, v)
        this.push_front(n)
        this.tbl[k] <- n
        this.count = this.count + 1
        return v + evicted_v
    }
    function maybe_head(i) {
        if ((i & 1) == 0) return null
        return this.head
    }
    function fetch_or_alloc(i) {
        local k = i & 7
        if (k in this.tbl) return this.tbl[k]
        local n = DNode(k, i * 3 + 1)
        this.push_front(n)
        this.tbl[k] <- n
        this.count = this.count + 1
        return n
    }
    function overwrite_slot(k, v) {
        local n = DNode(k, v)
        this.tbl[k] <- n
        return n.v
    }
    function walk_sum(limit) {
        local cur = this.head
        local s = 0
        local steps = 0
        while (cur != null && steps < limit) {
            s = s + cur.v
            cur = cur.next
            steps = steps + 1
        }
        return s
    }
}

class Box {
    v = 0
    hits = 0
    after = 0
    next = null
    empty = null
    constructor(v) {
        this.v = v
        this.hits = 0
        this.after = 0
        this.next = null
        this.empty = null
    }
    function bump(d) {
        this.v = this.v + d
        return this.v
    }
}

function run_shared_loop(st, fn, n) {
    local total = 0
    for (local i = 0; i < n; i++) {
        total = (total + fn(st, i)) & 0x3fffffff
    }
    return total
}

function build_bst(lo, hi) {
    if (lo > hi) return null
    local mid = (lo + hi) >> 1
    local node = TNode(mid * 2, mid * 17 + 3)
    node.left = build_bst(lo, mid - 1)
    node.right = build_bst(mid + 1, hi)
    return node
}

function sum_bst_hits(n) {
    if (n == null) return 0
    return n.hits + sum_bst_hits(n.left) + sum_bst_hits(n.right)
}

// Count visits through a search tree.
function t01_step(tree, i) {
    local k = ((i * 37 + 11) & 127)
    return tree.find_and_hit(k)
}
function test_t01() {
    local root = build_bst(0, 63)
    local res = run_shared_loop(root, t01_step, 300)
    print(format("VALUE T01\tres=%d\thits=%d\n", res, sum_bst_hits(root)))
}

// Non-zero start, empty trip, 64-bit integer edge values.
function t02_step(st, i) {
    local x = (0x7fffffffffffff00 + i) ^ (i << 5)
    local y = (x >> 3) + (x >>> 61)
    st.v = (st.v + (y & 0xffff)) & 0x3fffffff
    return st.v
}
function run_nonzero_start(st, start, n) {
    local acc = 123
    for (local i = start; i < n; i++) {
        acc = (acc + st.bump(i & 7)) & 0x3fffffff
    }
    return acc
}
function test_t02() {
    local b = Box(5)
    local empty = run_nonzero_start(b, 10, 5)
    local r1 = run_nonzero_start(b, 7, 107)
    local r2 = run_shared_loop(b, t02_step, 200)
    print(format("VALUE T02\tempty=%d\tr1=%d\tr2=%d\tbv=%d\n", empty, r1, r2, b.v))
}

// Doubly-linked list rotation, allocation, dead and live delete.
function t03_step_dead(rm, i) {
    local k = (i * 5 + (i >> 2)) & 15
    return rm.put_dead_del(k, i * 3 + 7)
}
function t03_step_live(rm, i) {
    local k = (i * 7 + 1) & 15
    return rm.put_live_del(k, i * 5 + 2)
}
function test_t03() {
    local _lock_dnode = DNode(0, 0)
    local rm1 = RingMap(6)
    local r1 = run_shared_loop(rm1, t03_step_dead, 250)
    local rm2 = RingMap(6)
    local r2 = run_shared_loop(rm2, t03_step_live, 250)
    print(format("VALUE T03\tr1=%d\tw1=%d\tc1=%d\tr2=%d\tw2=%d\tc2=%d\n",
                 r1, rm1.walk_sum(20), rm1.count, r2, rm2.walk_sum(20), rm2.count))
}

// Nullable return joining null and an instance under reference counting.
function t04_step(rm, i) {
    local k = i & 7
    rm.put_dead_del(k, i + 1)
    local p = rm.maybe_head(i)
    local q = null
    if (p != null) q = p
    if (q != null) return q.v
    return 11
}
function test_t04() {
    local rm = RingMap(4)
    local r = run_shared_loop(rm, t04_step, 200)
    print(format("VALUE T04\tr=%d\tc=%d\n", r, rm.count))
}

// Direct non-callback loop and owned caller slots.
function run_direct_uid0_owned(rm, n) {
    local total = 0
    for (local i = 0; i < n; i++) {
        local node = rm.fetch_or_alloc(i)
        total = (total + node.v) & 0x3fffffff
        rm.put_dead_del((i + 3) & 7, i)
    }
    return total
}
function test_t05() {
    local rm = RingMap(4)
    local r = run_direct_uid0_owned(rm, 200)
    print(format("VALUE T05\tr=%d\tc=%d\tw=%d\n", r, rm.count, rm.walk_sum(20)))
}

// Aliasing (self-assignment with _uiRef==1, self-cycle, 2-cycle graph).
function t06_self_assign(b, i) {
    b.next = b.next
    b.next.v = b.next.v + (i & 3)
    return b.next.v
}
function t06_self_cycle(b, i) {
    local n = DNode(i, i * 2 + 1)
    n.next = n
    local x = n.next.next.v
    n.next = null
    return x
}
function t06_two_cycle(b, i) {
    b.v = b.v + 1
    b.next.v = b.next.v + 2
    return b.next.next.v
}
function test_t06() {
    local b1 = Box(10)
    b1.next = Box(20)
    local r1 = run_shared_loop(b1, t06_self_assign, 150)

    local b2 = Box(0)
    local r2 = run_shared_loop(b2, t06_self_cycle, 150)

    local c1 = Box(1)
    local c2 = Box(2)
    c1.next = c2
    c2.next = c1
    local r3 = run_shared_loop(c1, t06_two_cycle, 150)
    c1.next = null
    c2.next = null
    print(format("VALUE T06\tr1=%d\tb1nv=%d\tr2=%d\tr3=%d\tc1=%d\tc2=%d\n", r1, b1.next.v, r2, r3, c1.v, c2.v))
}

// Aliased roots and table newSLOT overwrite of existing key.
function run_two_roots(r1, r2, n) {
    local acc = 0
    for (local i = 0; i < n; i++) {
        r1.bump(3)
        acc = (acc + r2.bump(1)) & 0x3fffffff
    }
    return acc
}
function t07_overwrite_step(rm, i) {
    return rm.overwrite_slot(i & 3, i * 7)
}
function test_t07() {
    local shared = Box(0)
    local r1 = run_two_roots(shared, shared, 100)
    local rm = RingMap(4)
    local r2 = run_shared_loop(rm, t07_overwrite_step, 150)
    print(format("VALUE T07\tr1=%d\tsv=%d\tr2=%d\ttbl0=%d\n", r1, shared.v, r2, rm.tbl[0].v))
}

// Evict an observed node and check weak reference expiry.
function test_t08() {
    local rm = RingMap(2)
    rm.put_dead_del(0, 100)
    rm.put_dead_del(1, 200)
    local victim_wr = rm.tail.weakref()
    local alive_before = victim_wr.ref() != null ? 1 : 0
    local r1 = run_shared_loop(rm, t03_step_dead, 50)
    local alive_after = victim_wr.ref() != null ? 1 : 0

    local rm2 = RingMap(2)
    local tbl_wr = rm2.tbl.weakref()
    local r2 = run_shared_loop(rm2, t03_step_dead, 50)
    print(format("VALUE T08\tab=%d\taa=%d\tr1=%d\tr2=%d\ttwr=%d\n",
                 alive_before, alive_after, r1, r2, tbl_wr.ref() != null ? 1 : 0))
}

// Guard rejections (delegate, non-int key, wrong field type, global class swap).
function test_t09() {
    local rm1 = RingMap(4)
    rm1.tbl.setdelegate({ fallback = 42 })
    local r1 = run_shared_loop(rm1, t03_step_dead, 40)

    local rm2 = RingMap(4)
    rm2.tbl["str_key"] <- DNode(99, 99)
    local r2 = run_shared_loop(rm2, t03_step_dead, 40)

    local rm3 = RingMap(4)
    local r3a = run_shared_loop(rm3, t03_step_dead, 30)
    local savedDNode = DNode
    DNode = AltNode
    local rm4 = RingMap(4)
    local r3b = run_shared_loop(rm4, t03_step_dead, 30)
    DNode = savedDNode

    local b = Box(0)
    local r4a = run_nonzero_start(b, 0, 20)
    local bf = Box(1.5)
    local r4e = "none"
    try { run_nonzero_start(bf, 0, 10) } catch (e) { r4e = e }

    print(format("VALUE T09\tr1=%d\tr2=%d\tr3a=%d\tr3b=%d\tw4=%d\tr4a=%d\tr4e=[%s]\n",
                 r1, r2, r3a, r3b, rm4.walk_sum(10), r4a, r4e))
}

// Guard failure before side effects (null GET and null SET).
function t10_pre_null_get(b, i) {
    local p = (i == 5) ? b.empty : b.next
    local x = p.v
    b.hits = b.hits + 1
    return x
}
function run_t10_get(b, n) {
    local acc = 0
    for (local i = 0; i < n; i++) acc = (acc + t10_pre_null_get(b, i)) & 0x3fffffff
    return acc
}
function t10_pre_null_set(b, i) {
    local p = (i == 5) ? b.empty : b.next
    p.v = i * 3
    b.hits = b.hits + 1
    return i
}
function run_t10_set(b, n) {
    local acc = 0
    for (local i = 0; i < n; i++) acc = (acc + t10_pre_null_set(b, i)) & 0x3fffffff
    return acc
}
function test_t10() {
    local bw = Box(0); bw.next = Box(7)
    local rw = run_t10_get(bw, 4)

    local b1 = Box(0); b1.next = Box(7)
    local e1 = "none"
    try { run_t10_get(b1, 10) } catch (e) { e1 = e }

    local b1ok = Box(0); b1ok.next = Box(9)
    local r1ok = run_t10_get(b1ok, 4) + run_t10_get(b1ok, 4)

    local bw2 = Box(0); bw2.next = Box(7)
    run_t10_set(bw2, 4)
    local b2 = Box(0); b2.next = Box(7)
    local e2 = "none"
    try { run_t10_set(b2, 10) } catch (e) { e2 = e }

    print(format("VALUE T10\trw=%d\th1=%d\te1=[%s]\tr1ok=%d\th2=%d\tb2nv=%d\te2=[%s]\n",
                 rw, b1.hits, e1, r1ok, b2.hits, b2.next.v, e2))
}

// Guard failure before side effects (missing table GET and DELETE).
function t11_pre_tbl_get(rm, i) {
    local k = (i == 5) ? 7777 : 0
    local n = rm.tbl[k]
    rm.hits = rm.hits + 1
    return n.v
}
function run_t11_get(rm, n) {
    local acc = 0
    for (local i = 0; i < n; i++) acc = (acc + t11_pre_tbl_get(rm, i)) & 0x3fffffff
    return acc
}
function t11_pre_tbl_del(rm, i) {
    local k = (i == 5) ? 7777 : i
    delete rm.tbl[k]
    rm.hits = rm.hits + 1
    return i
}
function run_t11_del(rm, n) {
    local acc = 0
    for (local i = 0; i < n; i++) acc = (acc + t11_pre_tbl_del(rm, i)) & 0x3fffffff
    return acc
}
function test_t11() {
    local rm1 = RingMap(4); rm1.put_dead_del(0, 42)
    run_t11_get(rm1, 4)
    rm1.hits = 0
    local e1 = "none"
    try { run_t11_get(rm1, 10) } catch (e) { e1 = e }

    local rm2 = RingMap(16)
    for (local j = 0; j < 10; j++) rm2.put_dead_del(j, j * 10)
    local rm2w = RingMap(16)
    for (local j = 0; j < 4; j++) rm2w.put_dead_del(j, j * 10)
    run_t11_del(rm2w, 4)
    local e2 = "none"
    try { run_t11_del(rm2, 10) } catch (e) { e2 = e }

    print(format("VALUE T11\th1=%d\te1=[%s]\th2=%d\te2=[%s]\n", rm1.hits, e1, rm2.hits, e2))
}

// Guard failure after side effects (post-mutation null GET and same-frame try/catch).
function t12_post_null_get(b, i) {
    b.hits = b.hits + 1
    local p = (i == 5) ? b.empty : b.next
    local x = p.v
    b.after = b.after + 1
    return x
}
function run_t12_loop(b, n) {
    local acc = 0
    for (local i = 0; i < n; i++) acc = (acc + t12_post_null_get(b, i)) & 0x3fffffff
    return acc
}
function run_t12_same_frame_try(b, n) {
    local acc = 0
    local err = "none"
    try {
        for (local i = 0; i < n; i++) {
            acc = acc + 10
            acc = acc + t12_post_null_get(b, i)
        }
    } catch (e) {
        err = e
    }
    return format("acc=%d,h=%d,a=%d,e=[%s]", acc, b.hits, b.after, err)
}
function test_t12() {
    local bw = Box(0); bw.next = Box(5)
    run_t12_loop(bw, 4)

    local b1 = Box(0); b1.next = Box(5)
    local e1 = "none"
    try { run_t12_loop(b1, 10) } catch (e) { e1 = e }

    local bw2 = Box(0); bw2.next = Box(5)
    run_t12_same_frame_try(bw2, 4)
    local b2 = Box(0); b2.next = Box(5)
    local sf = run_t12_same_frame_try(b2, 10)

    print(format("VALUE T12\th1=%d\ta1=%d\te1=[%s]\tsf=(%s)\n", b1.hits, b1.after, e1, sf))
}

// Guard failure after side effects (post-mutation null SET with live owned allocation).
function t13_post_null_set(rm, i) {
    rm.hits = rm.hits + 1
    local fresh = DNode(i, i * 10)
    local tgt = (i == 5) ? rm.empty : rm.head
    tgt.next = fresh
    rm.after = rm.after + 1
    return i
}
function run_t13_loop(rm, n) {
    local acc = 0
    for (local i = 0; i < n; i++) acc = (acc + t13_post_null_set(rm, i)) & 0x3fffffff
    return acc
}
function test_t13() {
    local rmw = RingMap(4); rmw.put_dead_del(0, 1)
    run_t13_loop(rmw, 4)

    local rm = RingMap(4); rm.put_dead_del(0, 1)
    local err = "none"
    try { run_t13_loop(rm, 10) } catch (e) { err = e }
    print(format("VALUE T13\th=%d\ta=%d\te=[%s]\thnv=%d\n", rm.hits, rm.after, err, rm.head.next.v))
}

// Guard failure after side effects (LRU unlink then missing DELETE key).
function run_t14_loop(rm, n) {
    local acc = 0
    for (local i = 0; i < n; i++) acc = (acc + t03_step_dead(rm, i)) & 0x3fffffff
    return acc
}
function test_t14() {
    local rmw = RingMap(4)
    run_t14_loop(rmw, 20)

    local rm = RingMap(4)
    rm.put_dead_del(10, 100)
    rm.put_dead_del(20, 200)
    rm.put_dead_del(30, 300)
    rm.put_dead_del(40, 400)
    delete rm.tbl[10]
    local err = "none"
    try { run_t14_loop(rm, 5) } catch (e) { err = e }
    print(format("VALUE T14\te=[%s]\tc=%d\ttailk=%d\theadk=%d\tw=%d\n",
                 err, rm.count, rm.tail.k, rm.head.k, rm.walk_sum(10)))
}

// Guard failure after side effects (post-mutation missing table GET).
function t15_post_tbl_get(rm, i) {
    rm.hits = rm.hits + 1
    local k = (i == 5) ? 8888 : 0
    local n = rm.tbl[k]
    rm.after = rm.after + 1
    return n.v
}
function run_t15_loop(rm, n) {
    local acc = 0
    for (local i = 0; i < n; i++) acc = (acc + t15_post_tbl_get(rm, i)) & 0x3fffffff
    return acc
}
function test_t15() {
    local rmw = RingMap(4); rmw.put_dead_del(0, 77)
    run_t15_loop(rmw, 4)

    local rm = RingMap(4); rm.put_dead_del(0, 77)
    local err = "none"
    try { run_t15_loop(rm, 10) } catch (e) { err = e }
    print(format("VALUE T15\th=%d\ta=%d\te=[%s]\n", rm.hits, rm.after, err))
}

// Shared header polymorphism and unsupported callback and heavy churn teardown.
function unsupported_cb(st, i) {
    return ("s" + i.tostring()).len()
}
function test_t16() {
    local b = Box(0); b.next = Box(3)
    local r_un = run_shared_loop(b, unsupported_cb, 20)
    local rm = RingMap(16)
    local r_churn = run_shared_loop(rm, t03_step_dead, 20000)
    local root = build_bst(0, 31)
    local r_bst = run_shared_loop(root, t01_step, 100)
    print(format("VALUE T16\tr_un=%d\tr_churn=%d\tc=%d\tr_bst=%d\n", r_un, r_churn, rm.count, r_bst))
}

test_t01()
test_t02()
test_t03()
test_t04()
test_t05()
test_t06()
test_t07()
test_t08()
test_t09()
test_t10()
test_t11()
test_t12()
test_t13()
test_t14()
test_t15()
test_t16()
