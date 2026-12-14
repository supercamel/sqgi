// Regression test for intermediate sq_wakeupvm return values accumulating on
// an async coroutine's stack. Each successful wake that suspends at the next
// await must discard that intermediate value; otherwise enough sequential
// awaits overflow the fixed-size thread stack and crash in SQVM::Push.

local GLib = import("GLib")

function check(cond, msg) { if (!cond) throw "[FAIL] " + msg }

// An ordinary helper must share a suspendable async stack. Invalid calls
// must leave the rejection handler and waiter list untouched.
local function waitFor(task) { return sqgi.wait(task) }
local function nested(task) { return {value = waitFor(task)} }
local function mustFail(fn) {
    local threw = false
    try { fn() } catch (_) { threw = true }
    check(threw, "invalid wait was accepted")
}
local unused = sqgi.Task()
mustFail(@() waitFor(unused))
local manual = newthread(function() {
    mustFail(@() waitFor(unused))
    return "done"
})
check(manual.call() == "done", "manual thread must stay under caller control")

local gateA = sqgi.Task(), gateB = sqgi.Task(), gateC = sqgi.Task()
local trace = [], failure = {reason = "broken"}, number = sqgi.Task()
number.resolve(12345)
local inner = async function(t) { return nested(t).value }
local runHelpers = async function() {
    mustFail(@() sqgi.wait())
    mustFail(@() sqgi.wait(null))
    mustFail(@() sqgi.wait(0))
    mustFail(@() sqgi.wait({}))
    mustFail(@() sqgi.wait(unused, unused))
    mustFail(@() [1].map(function(_) { return waitFor(unused) }))
    mustFail(@() [1].map(function(_) { return waitFor(number) }))
    check(nested(number).value == 12345, "settled value changed")

    // Nested launches must restore the starting caller. Neither async
    // body has an installed binding before its first suspension.
    local child = inner(gateA)
    trace.append("start")
    local value = nested(child).value
    trace.append(value)
    try { waitFor(gateB) } catch (e) { trace.append(e == failure ? "caught" : "wrong") }
    try { waitFor(gateC) } catch (e) {
        check(e.__cancelled && e.reason == "stop", "lost cancellation reason")
        trace.append("cancelled")
    }
    return value
}
local operation = runHelpers()
check(!operation.__done && trace.len() == 1, "suspending helper ran synchronously")
check(unused.__waiters.len() == 0 && !unused.__rejection_handled, "invalid wait observed a task")
local ctx = GLib.MainContext.default()
local function drain() {
    for (local i = 0; i < 32; ++i) {
        if (!ctx.iteration(false)) break
    }
}
gateA.resolve("ok")
collectgarbage()
check(trace.len() == 1, "helper resumed inline")
drain()
check(trace.len() == 2 && gateB.__waiters.len() == 1, "lost subsequent wait")
gateB.reject(failure)
collectgarbage()
drain()
check(gateC.__waiters.len() == 1, "lost wait after rejection")
gateC.cancel("stop")
drain()
check(trace.join(",") == "start,ok,caught,cancelled" && operation.__result == "ok",
      "helper result or order")
local again = inner(gateB)
check(again.__done && again.__has_error && again.__error == failure, "immediate rejection lost")
again.catch(function(_) {})

// Native task access must follow the current table after rehash and deletion.
local shifted = sqgi.Task()
for (local i=0; i<100; i++) shifted["extra" + i] <- i
delete shifted.__done
delete shifted.__result
shifted.resolve("first")
shifted.reject("late")
local read = async function(t) { return await t }
local reread = read(shifted)
check(reread.__result == "first" && shifted.__rejection_handled, "moved fields")
shifted.__result = "changed"
check(read(shifted).__result == "changed", "task fields must stay observable")
local plain = {__sqgi_task=1}
check(read(plain).__result == plain, "task markers must be boolean")
local detached = shifted.getdelegate().resolve
local bad = false
try { detached.call({}, 7) } catch (_) { bad = true }
check(bad, "wrong task receiver")

// An immediate result must outlive its child VM, even when another
// async call reuses that child's stack before we inspect the result.
local fast = async function(value) {
    if (value < 0) throw {code = value}
    return @() value
}
local kept = []
for (local i = 0; i < 100; ++i) {
    local task = fast(i)
    check(task.__done && !task.__has_error, "immediate completion")
    kept.append(task)
}
local rejected = fast(-7)
check(rejected.__done && rejected.__has_error, "immediate rejection")
local caught = null
rejected.catch(function(e) { caught = e.code })
collectgarbage()
foreach (i, task in kept) {
    check(task.__result() == i, "closed outer overwritten")
    check(task.__waiters != rejected.__waiters, "tasks must not share waiters")
}
local gate = sqgi.Task()
local delayed = async function() {
    local saved = 42
    await gate
    return saved
}
local waiting = delayed()
check(!waiting.__done, "delayed completion")
for (local i = 0; i < 100; ++i) fast(i)
collectgarbage()
gate.resolve(null)
check(!waiting.__done, "wakes stay asynchronous")

// The fast await path and regular continuations share the same ordered list.
local mixed = sqgi.Task()
local order = []
local watch = async function(name) {
    local result = await mixed
    order.append(name)
    return result
}
local first = watch("first")
local second = mixed.then(function(value) { order.append("second"); return value })
local third = watch("third")
local saved = mixed.__waiters
check(saved.len() == 3 && saved[0].kind == "await" && saved[1].kind == "then", "waiter layout")
for (local i = 0; i < 100; ++i) saved[0]["field" + i] <- i
// A delegated property must still be resolved by ordinary Squirrel lookup.
local original = saved[2]
saved[2] = {kind = "await"}.setdelegate({coro = original.coro})
saved.insert(0, {kind = "await", coro = "invalid"})
saved.insert(0, {kind = "await"})
collectgarbage()
mixed.resolve(123)
check(order.len() == 0 && mixed.__waiters.len() == 0 && saved.len() == 5,
      "dispatch must be deferred and retain the previous list")
local broken = sqgi.Task()
broken.__waiters = {}
local failed = read(broken)
check(failed.__done && failed.__has_error, "malformed waiter list must reject")
failed.catch(function(_) {})

local AWAIT_PAIRS = 2048
local loop = GLib.MainLoop.new(null, false)
local result = null
local err = null

async function many_sequential_awaits() {
    for (local i = 0; i < AWAIT_PAIRS; i++) {
        // Task settlement resumes through sqgi_wake_idle_cb.
        local task_elapsed = await sqgi.sleep(0)
        check(task_elapsed >= 0, "sqgi.sleep returned a negative duration")

        // Awaiting an integer resumes through sqgi_await_timeout_cb.
        local timeout_elapsed = await 0
        check(timeout_elapsed >= 0, "integer await returned a negative duration")
    }
    return AWAIT_PAIRS * 2
}

many_sequential_awaits().then(
    function(value) {
        result = value
        loop.quit()
    },
    function(error) {
        err = error
        loop.quit()
    }
)

loop.run()
check(order.join(",") == "first,second,third", "mixed continuation order")
foreach (t in [first, second, third])
    check(t.__done && !t.__has_error && t.__result == 123, "mixed waiter result")
check(caught == -7, "immediate rejection value lost")
check(waiting.__done && waiting.__result == 42, "pending task lost its binding")

check(err == null, "sequential awaits rejected: " + err)
check(result == AWAIT_PAIRS * 2,
      "wrong final result: got " + result +
      ", expected " + (AWAIT_PAIRS * 2))

print("test_async_stack_balance.nut passed (" + result +
      " sequential awaits)\n")
