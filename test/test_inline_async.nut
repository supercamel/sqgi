local GLib = import("GLib")
local ctx = GLib.MainContext.default()
local function check(test, message) { if (!test) throw message }
local function drain() {
    for (local i = 0; i < 64 && ctx.iteration(false); ++i) {}
}
local function waiter(task) {
    check(task.__waiters.len() == 1, "missing or duplicate waiter")
    return task.__waiters[0].coro
}
local function rejected(fn) {
    try { fn() } catch (_) { return }
    throw "expected invalid wrapper"
}
rejected(@() sqgi.inline_async())
rejected(@() sqgi.inline_async(function() {}))
rejected(@() sqgi.inline_async(sqgi.wait))
local raw = async function(gate, bias = 3) { return (await gate) + bias }
local step = sqgi.inline_async(raw)
local run = async function(fn, a, b, c) {
    await a
    local result = await fn(b)
    await c
    return result
}
foreach (f in [step, raw]) {
    local a = sqgi.Task(), b = sqgi.Task(), c = sqgi.Task()
    local task = run(f, a, b, c)
    local initial = waiter(a)
    a.resolve(null)
    drain()
    check((initial == waiter(b)) == (f == step), "wrong frame selection")
    collectgarbage()
    b.resolve(10)
    drain()
    check(waiter(c) == initial, "lost caller")
    c.resolve(null)
    drain()
    check(task.__result == 13, "default argument lost")
}
local C = class {
    offset = 7
    async function load(gate, ...) {
        return offset + (await gate) + vargv[0] + vargv[1]
    }
}
C.load <- sqgi.inline_async(C.load)
local D = class extends C {
    async function load(gate, x, y) { return (await gate) - x - y }
}
local invoke = async function(instance, gate) { return await instance.load(gate, 1, 2) }
foreach (obj in [C(), D()]) {
    local pending = sqgi.Task()
    local task = invoke(obj, pending)
    pending.resolve(6)
    drain()
    check(task.__result == (obj instanceof D ? 3 : 16), "override or receiver lost")
}
local env = {bias = 13}
local readBias = async function(value) { return bias + value }
local bound = sqgi.inline_async(readBias.bindenv(env))
local instant = sqgi.Task()
instant.resolve(8)
local boundCall = async function() { return await bound(1) }
check(bound(2).__result == 15 && boundCall().__result == 14, "bound receiver")
local nested = sqgi.Task()
local identity = sqgi.inline_async(async function(x) { return x })
local pass = async function(x) { return await identity(x) }
local tail = async function(x) { return await pass(x) }
check(tail(nested).__result == nested, "returned Task awaited twice")
check(pass(99999).__result == 99999, "integer return slept")
local helper = sqgi.inline_async(async function(gate, code) {
    await gate
    throw code
})
local failure = {code = 7}
local rescue = async function(gate) {
    try { await helper(gate, failure) } catch (e) { return e }
}
check(rescue(instant).__result == failure, "immediate error")
local delayed = sqgi.Task()
local caught = rescue(delayed)
delayed.resolve(null)
drain()
check(caught.__result == failure, "error on resume")
local cancelled = sqgi.Task()
local cancelResult = rescue(cancelled)
cancelled.cancel("stop")
drain()
check(cancelResult.__result.__cancelled && cancelResult.__result.reason == "stop", "cancel reason")
local wrong = async function() {
    try { await step() } catch (e) { return e }
}
check(wrong().__result.find("wrong number") != null, "wrong arity")
local spawn = async function(gate) {
    local t = step(gate)
    return t
}
local g = sqgi.Task()
local separate = spawn(g).__result
check(!separate.__done && separate != null, "unawaited call lost its task")
local done = false
separate.then(function(result) { done = result == 11 })
g.resolve(8)
drain()
check(done, "independent call completion")
local stored = async function(fn, gate) {
    local t = fn(gate)
    return [t, await t]
}
local a = sqgi.Task()
local pending = stored(step, a)
check(!pending.__done, "stored call unexpectedly completed")
a.resolve(9)
drain()
check(pending.__result[0].__result == 12 && pending.__result[1] == 12, "stored task lost")
local assign = async function() {
    local t
    local result = await (t = step(instant))
    return [t, result]
}
local assigned = assign().__result
check(assigned[0].__result == 11 && assigned[1] == 11, "assignment must expose a Task")
local prior = sqgi.__await
local calls = 0
sqgi.__await = function(value) {
    ++calls
    check(value.__done, "replacement await requires a Task")
    return value.__result
}
local custom = pass(5)
sqgi.__await = prior
check(custom.__result == 5 && calls == 1, "replacement await bypassed")

// Force the value stack and call frame vector to grow while retaining
// the awaited closure, then unwind through all frames after suspension.
local deep = null
deep = sqgi.inline_async(async function(gate, depth) {
    if (!depth) return await gate
    return 1 + (await deep(gate, depth - 1))
})
local trigger = sqgi.Task()
local chain = deep(trigger, 300)
collectgarbage()
trigger.resolve(33)
drain()
check(chain.__result == 333, "nested frames lost on stack growth")
for (local i = 0; i < 5000; ++i) {
    check(pass(i).__result == i && invoke(C(), instant).__result == 18, "hot direct call")
}

// Plain methods can forward an opted-in Task straight into an await.
// Only the actual call and return sequence is eligible, including when
// Squirrel has already collapsed an intervening Squirrel tail call.
local function forward(gate) { return step(gate) }
local function again(gate) { return forward(gate) }
local function inspect(gate) {
    local t = step(gate)
    check(!t.__done, "forwarded Task observed after completion")
    return t
}
local function guarded(gate) {
    try { return step(gate) }
    catch (_) { throw "a forwarding helper caught a rejection" }
}
foreach (fn in [forward, again, inspect, guarded]) {
    local first = sqgi.Task(), gate = sqgi.Task(), last = sqgi.Task()
    local job = run(fn, first, gate, last)
    local origin = waiter(first)
    first.resolve(null)
    drain()
    check((waiter(gate) == origin) == (fn == forward || fn == again), "forwarding frame selection")
    collectgarbage()
    gate.resolve(19)
    drain()
    check(waiter(last) == origin, "lost outer caller after forwarded result")
    last.resolve(null)
    drain()
    check(job.__result == 22, "forwarding helper changed result")
}
local relay = async function(fn, gate) {
    try { return await fn(gate) } catch (e) { return e }
}
foreach (fn in [forward, guarded]) {
    local gate = sqgi.Task()
    local thrown = relay(fn, gate)
    gate.reject(failure)
    drain()
    check(thrown.__result == failure, "forwarded error reached wrong handler")
    local stopped = sqgi.Task()
    local result = relay(fn, stopped)
    stopped.cancel("cancel forwarding")
    drain()
    check(result.__result.__cancelled && result.__result.reason == "cancel forwarding", "forwarded cancellation")
}
local function passValue(value) { return identity(value) }
check(relay(passValue, nested).__result == nested, "forwarded Task awaited twice")
check(relay(passValue, 90000).__result == 90000, "forwarded integer slept")
local function missing(gate) { return step() }
check(relay(missing, instant).__result.find("wrong number") != null, "forwarded arity error")
local ignore = async function() {
    await forward(instant)
    return 77
}
check(ignore().__result == 77, "discarded return slot")
local parked = sqgi.Task()
local sample = stored(forward, parked)
check(!sample.__done, "stored forwarded Task resolved early")
parked.resolve(11)
drain()
check(sample.__result[0].__result == 14 && sample.__result[1] == 14, "stored forwarded Task lost")
print("test_inline_async.nut passed\n")
