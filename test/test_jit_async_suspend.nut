// Regression test: JIT-compiled functions that suspend via coroutine/async
// await must materialize live unboxed scalar registers and virtual instances
// to the VM stack before returning SQ_JIT_NATIVE_SUSPENDED, and direct closure
// calls must propagate suspension and preserve caller target slots.

local GLib = import("GLib")

function check(cond, msg) {
    if (!cond) throw "test_jit_async_suspend: " + msg
}

// 1. Unboxed bool/int/float locals preserved across discarded `await sqgi.sleep(0)`
//    (matches RouteTastic's candidate_segment_clear_async pattern with default param).
function check_bool(a, b, opts = null) {
    return (a + b) > 0 && opts == null
}

async function async_bool_default(a, b, opts = null) {
    local clear = check_bool(a, b, opts)
    local sum = a + b
    local scaled = sum.tofloat() * 1.5
    await sqgi.sleep(0)
    check(sum == a + b, "unboxed int local corrupted across await")
    check(scaled == (a + b).tofloat() * 1.5, "unboxed float local corrupted across await")
    return clear
}

// 2. Captured await result alongside live unboxed locals.
async function async_add_one(x) {
    local val = x + 1
    await sqgi.sleep(0)
    return val
}

async function async_captured_result(a, b) {
    local left = a * 3
    local right = b * 5
    local mid = await async_add_one(left + right)
    return left + right + mid
}

// 3. Multiple sequential awaits inside a loop with unboxed accumulators.
async function async_loop_accum(n) {
    local total = 0
    local ftotal = 0.0
    for (local i = 1; i <= n; i++) {
        total += i
        ftotal += i.tofloat() * 0.5
        await sqgi.sleep(0)
    }
    check(ftotal == total.tofloat() * 0.5, "float accumulator mismatch across awaits")
    return total
}

// 4. Virtual class instance (SROA candidate) live across await.
class Pair {
    x = 0
    y = 0
    constructor(a, b) {
        this.x = a
        this.y = b
    }
}

async function async_vinst_across_await(a, b) {
    local p = Pair(a, b)
    local extra = a + b
    await sqgi.sleep(0)
    return p.x * 10 + p.y + extra
}

// 5. Raw coroutine thread calling suspend() with live unboxed locals.
function coro_suspend(a, b) {
    local kept = a * 7 + b
    local fkept = (a + b).tofloat() * 0.25
    local resumed = suspend(a + b)
    check(fkept == (a + b).tofloat() * 0.25, "coro float local corrupted across suspend")
    return kept + resumed
}

// Exercise raw coroutine suspend across JIT compilation threshold.
for (local i = 0; i < 12; i++) {
    local co = newthread(coro_suspend)
    local yielded = co.call(i, i + 1)
    check(yielded == 2 * i + 1, "coroutine yield mismatch at " + i)
    local final_val = co.wakeup(100)
    local expected = (i * 7 + (i + 1)) + 100
    check(final_val == expected, "coroutine return mismatch at " + i + ": got " + final_val + " expected " + expected)
}

local loop = GLib.MainLoop.new(null, false)
local err = null

async function run_async_tests() {
    for (local i = 0; i < 12; i++) {
        local ok = await async_bool_default(i + 1, 2)
        check(ok == true, "async_bool_default(true) failed at " + i + ": got " + ok)
        local bad = await async_bool_default(-5, 2)
        check(bad == false, "async_bool_default(false) failed at " + i + ": got " + bad)

        local cap = await async_captured_result(i, i + 2)
        local lr = i * 3 + (i + 2) * 5
        check(cap == lr + (lr + 1), "async_captured_result failed at " + i)

        local acc = await async_loop_accum(4)
        check(acc == 10, "async_loop_accum failed at " + i)

        local vi = await async_vinst_across_await(i + 1, i + 2)
        check(vi == (i + 1) * 10 + (i + 2) + (2 * i + 3), "async_vinst_across_await failed at " + i)
    }

    // Regression: JIT-compiled functions returning closures that capture locals
    // (e.g. sqgi.all) must close open outers BEFORE cleanup_dirty_boxed nulls slots.
    local function make_adder(base_val) {
        local box = { v = base_val }
        return function(x) { return box.v + x }
    }
    for (local i = 0; i < 6; i++) {
        local add = make_adder(i * 10)
        check(add(5) == i * 10 + 5, "closure outer preserved after JIT return at " + i)
    }
    local both = await sqgi.all([sqgi.sleep(1), sqgi.sleep(1)])
    check(both.len() == 2, "sqgi.all resolves under JIT")

    print("test_jit_async_suspend.nut passed\n")
}

run_async_tests()
    .then(function(_) { loop.quit() })
    .catch(function(e) { err = e; loop.quit() })

loop.run()
if (err != null) throw err
