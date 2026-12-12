// Each gate starts pending. No ordering assumption about wall-clock timers.
local GLib = import("GLib")
local context = GLib.MainContext.default()

function check_async(condition, message) {
    if (!condition) throw message
}

class AsyncAccount {
    state = 0
    async function resume_work(gate, n) {
        local sum = this.state
        for (local i = 0; i < n; ++i) sum = (sum + 3 * i) & 65535
        this.state = sum
        local change = await gate
        local total = change + this.state
        for (local j = 0; j < n; ++j) total = (total + 5 * j) & 65535
        this.state = total
        return total + sum
    }

    async function relay(gate, n, bias = 7) {
        local saved = this.state
        local result = await this.resume_work(gate, n)
        return result + saved + bias
    }

    async function recover(gate, ready, next) {
        local saved = this.state
        local error = null
        try { await this.relay(gate, 19) } catch (e) { error = e }
        ready.resolve(true)
        local v = await next
        return [error, saved, this.state + v]
    }

    function yield_once(x) {
        this.state = this.state + 1
        local result = suspend(x + 4)
        this.state = this.state + 1
        return result + x
    }

    // The postfix updates keep this body out of the LLVM SSA inliner.
    function yield_postfix(x) {
        this.state++
        local result = suspend(x + 4)
        this.state++
        return result + x
    }
}

function call_postfix(account, x) {
    account.state = account.state + 10
    local result = account.yield_postfix(x)
    return result + 100
}

function call_yielding_method(account, x) {
    local got = account.yield_once(x)
    return got + 100
}

function catch_wakeup(account, x) {
    try {
        local got = account.yield_once(x)
        return got + 100
    } catch (error) {
        if (error != "stop") throw error
        return -1234
    }
}

function tail_yield(account, x) { return account.yield_once(x) }
function indirect_yield(account, x, method) {
    local value = method(account, x)
    return value + 10
}

class PausedInit {
    code = 0
    constructor(x) {
        this.code = x
        local delta = suspend(this)
        this.code = this.code + delta
    }
}

function construct_and_resume(x) {
    local instance = PausedInit(x)
    return instance
}

for (local k = 0; k < 6; ++k) {
    local co = newthread(construct_and_resume)
    local first = co.call(k)
    check_async(first.code == k && co.getstatus() == "suspended", "constructor yield")
    local final = co.wakeup(32)
    check_async(first == final && first.code == k + 32 && co.getstatus() == "idle", "constructor identity")
    printf("VALUE constructor %d %d\n", k, first.code)
}

for (local k = 0; k < 24; ++k) {
    local account = AsyncAccount()
    local mode = k % 5
    local co = newthread([catch_wakeup, call_yielding_method, tail_yield, indirect_yield, call_postfix][mode])
    local first = mode == 3 ? co.call(account, k, call_yielding_method) : co.call(account, k)
    local before = mode == 4 ? 11 : 1
    check_async(first == k + 4 && account.state == before && co.getstatus() == "suspended", "first yield")
    local result = mode == 0 ? co.wakeupthrow("stop") : co.wakeup(15)
    local expected = mode == 0 ? -1234 : k + 15 + [0, 100, 0, 110, 100][mode]
    check_async(result == expected && co.getstatus() == "idle", "wrong return after wakeup")
    check_async(account.state == (mode == 0 ? 1 : before + 1), "replayed or lost a write")
    printf("VALUE coroutine %d %d %d\n", k, result, account.state)
}

// Re-enter the main context while a timeout is on the stack. The idle
// callback settles the task. Its waiter must observe the final write.
async function dispatch_nested(step) {
    local gate = sqgi.Task()
    local counter = 0
    local function settle() {
        counter += 3
        gate.resolve(counter + step)
        return false
    }
    local function schedule() {
        counter += 2
        GLib.idle_add(0, settle)
        for (local i = 0; i < 32 && counter == 2; ++i) context.iteration(false)
        counter += 7
        return false
    }
    sqgi.timeout_add(0, schedule)
    local value = await gate
    return value * 100 + counter
}

async function check_methods() {
    for (local k = 0; k < 6; ++k) {
        local a = AsyncAccount(), b = AsyncAccount()
        a.state = k + 2
        b.state = k + 20
        local left = sqgi.Task(), right = sqgi.Task()
        local n = 1200 + k
        local triangle = n * (n - 1) / 2
        local a1 = (a.state + 3 * triangle) & 65535
        local b1 = (b.state + 3 * triangle) & 65535
        local ta = a.relay(left, n)
        local tb = b.relay(right, n, 3)
        check_async(a.state == a1 && b.state == b1, "did not reach both awaits")
        a.state += 10
        b.state -= 5
        right.resolve(9)
        local rb = await tb
        local b2 = (b1 - 5 + 9 + 5 * triangle) & 65535
        check_async(b.state == b2 && rb == b2 + b1 + k + 20 + 3, "wrong second receiver")
        check_async(a.state == a1 + 10, "first receiver resumed early")
        left.resolve(6)
        local ra = await ta
        local a2 = (a1 + 10 + 6 + 5 * triangle) & 65535
        check_async(a.state == a2 && ra == a2 + a1 + k + 2 + 7, "wrong first receiver")
        // Reuse the same compiled method with an already settled task.
        local immediate = await a.resume_work(left, 2)
        local prior = (a2 + 3) & 65535
        local after = (prior + 6 + 5) & 65535
        check_async(a.state == after && immediate == prior + after, "synchronous await")

        local pending = sqgi.Task(), ready = sqgi.Task(), next = sqgi.Task()
        local recovery = a.recover(pending, ready, next)
        local marker = { index = k }
        if (k % 2 == 0) pending.reject(marker)
        else pending.cancel("cancelled")
        // The ready waiter runs after recover has suspended on next.
        await ready
        a.state = 31 + k
        next.resolve(4)
        local values = await recovery
        if (k % 2 == 0) check_async(values[0] == marker, "rejected object identity")
        else check_async(values[0].__cancelled && values[0].reason == "cancelled", "cancel payload")
        check_async(values[1] == after && values[2] == 35 + k, "recovery locals")
        printf("VALUE await %d %d %d %d\n", k, ra, rb, values[2])
        local nested = await dispatch_nested(k)
        check_async(nested == 512 + k * 100, "nested callback order")
        printf("VALUE nested %d %d\n", k, nested)
    }
}

local loop = GLib.MainLoop.new(null, false)
local failure = null
local done = false
check_methods().then(function(_) { done = true; loop.quit() })
               .catch(function(e) { failure = e; loop.quit() })
loop.run()
if (failure != null) throw failure
check_async(done, "async tests did not finish")

// Each callback is installed by a completed coroutine. Retain its own
// captured state across repeat dispatch, including through collection.
async function install_source(kind, event) {
    local calls = 0
    local function on_tick() {
        calls = calls + 1
        local total = event.value
        for (local i = 0; i < 80; ++i) total += i + calls
        event.value = total
        event.calls = calls
        return calls < 12
    }
    if (kind == 0) return sqgi.timeout_add(0, on_tick)
    if (kind == 1) return GLib.timeout_add(0, 0, on_tick)
    return GLib.idle_add(0, on_tick)
}

function stop_glib_timer() { return false }
function stop_glib_idle() { return false }
function stop_sqgi_timer() { return false }

for (local k = 0; k < 4; ++k) {
    local sources = [
        GLib.timeout_add(0, 0, stop_glib_timer),
        GLib.idle_add(0, stop_glib_idle),
        sqgi.timeout_add(0, stop_sqgi_timer)
    ]
    local events = []
    for (local i = 0; i < 3; ++i) {
        events.append({value = k, calls = 0})
        install_source(i, events[i])
    }
    local function cancelled() { events[0].value = -1; return false }
    check_async(sqgi.source_remove(sqgi.timeout_add(0, cancelled)), "SQGI source removal")
    check_async(GLib.source_remove(GLib.timeout_add(0, 0, cancelled)), "GLib source removal")
    collectgarbage()
    for (local i = 0; i < 32; ++i) context.iteration(false)
    foreach (id in sources) check_async(context.find_source_by_id(id) == null, "source did not stop")
    foreach (id, event in events) {
        check_async(event.calls == 12 && event.value == k + 44160, "callback state")
        printf("VALUE source %d %d %d %d\n", k, id, event.calls, event.value)
    }
}

// The same timer sees a fresh child on each dispatch. Change its class
// once, then return to the original class after collecting the old child.
class TickCounter {
    value = 0
    function advance(i) { this.value += i; return this.value }
}
class ReverseCounter extends TickCounter {
    function advance(i) { this.value -= i; return this.value }
}
class TickOwner {
    child = null
    function record(i) { return this.child.advance(i) }
}
function accumulate_ticks(owner, n) {
    local total = 0
    for (local i = 0; i < n; ++i) total += owner.record(i)
    return total
}

local owner = TickOwner(), readings = []
local function change_counter() {
    local k = readings.len()
    owner.child = k == 2 ? ReverseCounter() : TickCounter()
    owner.child.value = k
    collectgarbage()
    local total = accumulate_ticks(owner, 1024)
    readings.append([total, owner.child.value])
    return k < 4
}
local timer = GLib.timeout_add(0, 0, change_counter)
for (local i = 0; i < 32 && context.find_source_by_id(timer) != null; ++i) context.iteration(false)
check_async(readings.len() == 5 && context.find_source_by_id(timer) == null, "timer lifetime")
foreach (k, pair in readings) {
    local sign = k == 2 ? -1 : 1
    local value = k + sign * (1023 * 1024 / 2)
    local total = k * 1024 + sign * (1023 * 1024 * 1025 / 6)
    check_async(pair[0] == total && pair[1] == value, "stale timer child or replayed write")
    printf("VALUE timer %d %d %d\n", k, pair[0], pair[1])
}
// A completed async installer leaves a repeating GLib callback in charge
// of two objects. Only the first callback argument changes between ticks.
class TickPair {
    left = null
    right = null
}
function swap_left(pair, i) {
    local old = pair.left
    pair.left = pair.right
    pair.right = old
    return pair.left.value
}
function swap_right(pair, i) {
    local old = pair.left
    pair.left = pair.right
    pair.right = old
    return pair.right.value + 100
}
function tick_bias(pair, i) { return i & 1 }
function run_tick_pair(pair, swap, bias, n) {
    local total = 0
    for (local i = 0; i < n; ++i) total += swap(pair, i) + bias(pair, i)
    return total
}
async function install_pair(pair, totals, source) {
    local function on_pair_tick() {
        collectgarbage()
        local k = totals.len()
        local fn = k == 1 ? swap_right : swap_left
        totals.append(run_tick_pair(pair, fn, tick_bias, 1025))
        return k < 2
    }
    source.id = GLib.timeout_add(0, 0, on_pair_tick)
}
local pair = TickPair(), totals = []
local left = TickCounter(), right = TickCounter()
left.value = 7
right.value = 23
pair.left = left
pair.right = right
local source = {id = 0}
install_pair(pair, totals, source)
collectgarbage()
for (local i = 0; i < 32; ++i) context.iteration(false)
check_async(source.id != 0 && context.find_source_by_id(source.id) == null, "pair timer lifetime")
check_async(totals.len() == 3 && pair.left == right && pair.right == left, "timer link identities")
foreach (k, total in totals) {
    // The first item selected is 23 on all three ticks.
    local expected = 512 * (7 + 23 + 1) + 23 + (k == 1 ? 102500 : 0)
    check_async(total == expected, "wrong timer callback or stale link")
    printf("VALUE links %d %d\n", k, total)
}
// Replace an array between repeat dispatches. The compiled loop must
// recheck the element types and length after the old array is collected.
class TickSampler {
    samples = null
    visits = 0
    function sample(i) {
        this.visits = this.visits + 1
        return this.samples[i & 3] * 0.5
    }
}
function sample_ticks(sampler, n) {
    local sum = 0.25
    for (local i = 0; i < n; ++i) sum += sampler.sample(i)
    return sum
}
local sampler = TickSampler(), samples = []
local function sample_tick() {
    local k = samples.len()
    sampler.samples = [k + 1.0, 2.0, 3.0, 4.0]
    if (k == 1) sampler.samples[2] = 7
    if (k == 2) sampler.samples.pop()
    sampler.visits = 0
    collectgarbage()
    local sum = 0.0, failed = false
    try { sum = sample_ticks(sampler, 1024) } catch (err) { failed = true }
    samples.append([sum, sampler.visits, failed])
    return k < 3
}
local sample_id = GLib.timeout_add(0, 0, sample_tick)
for (local i = 0; i < 32 && context.find_source_by_id(sample_id) != null; ++i) context.iteration(false)
check_async(samples.len() == 4 && context.find_source_by_id(sample_id) == null, "sample timer lifetime")
foreach (k, row in samples) {
    local expected = k == 2 ? 0.0 : 0.25 + 128 * (10 + k + (k == 1 ? 4 : 0))
    check_async(row[0] == expected && row[1] == (k == 2 ? 4 : 1024) && row[2] == (k == 2),
                "stale sample array or replayed visit")
    printf("VALUE sample %d %.17g %d\n", k, row[0], row[1])
}
print("async methods and callbacks passed\n")
