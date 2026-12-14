# Chapter 9 - Async, Tasks, and Cancellation

SQGI ships with first-class asynchronous programming: `async` functions, the `await` keyword, awaitable tasks, and structured cancellation. This chapter is the most important one for writing real GLib/GIO programs.

## 9.1 Why async?

Most useful work in a GUI or networked program **waits**: reading a file, fetching a URL, waiting for a timeout. If your code blocks the main thread while waiting, the UI freezes and other events can't be processed.

The classic answer is callbacks: "when the file is ready, call this function". Callbacks work but they fragment your logic. Async/await lets you **write linear code** that pauses at each `await` and resumes when the value is available, with the main loop still alive in the gaps.

```squirrel
// Looks sequential, but the main loop keeps running between awaits:
async function load_and_count(path) {
    local data = await file_load(path)
    local n    = await count_words(data)
    print(path + ": " + n + " words\n")
}
```

## 9.2 The mental model: tasks

Every awaitable thing in SQGI is a **Task**. A task is a small object with three possible states:

- **Pending** — no result yet.
- **Resolved** — has a value.
- **Rejected** — has an error.

When you `await task`, your code pauses until the task transitions out of "pending", then either yields the value (resolved) or throws the error (rejected).

You create tasks in a few ways:

| Source | What you get |
|---|---|
| `sqgi.Task()` | A new pending task you control |
| `sqgi.sleep(ms)` | Resolves with elapsed ms after `ms` milliseconds |
| `sqgi.timeout_add(ms, fn)` | Low-level GLib timer (returns source id, not a task) |
| `sqgi.gio_async(initiator, finisher)` | Wraps a GIO `_async/_finish` pair as a task |
| `await obj.method_async(...)` | Auto-wrapping of any GI async method |
| `await kernel.fn_async(...)` | Threaded native [typed kernel](../kernels/README.md#async-threaded-kernels) execution (cancellable via `task.cancel()`) |
| Calling an `async function(...)` | The call itself returns a Task |
| `sqgi.all(tasks)` / `sqgi.race(tasks)` | Combinator tasks |

## 9.3 The `async` and `await` keywords

`async` marks a function whose result is automatically a Task:

```squirrel
async function load_file(path) {
    local Gio = import("Gio")
    local f = Gio.File.new_for_path(path)
    return await f.load_contents_async(null)  // returns [contents, etag]
}
```

`await expr` evaluates `expr`. If it's a task, the function pauses until it settles, and the await expression evaluates to the resolved value (or throws the rejection). An integer waits for that many milliseconds. Other plain values pass through unchanged.

You can only use `await` inside an `async` function.

### Calling an async function

```squirrel
local task = load_file("/etc/hostname")  // returns a Task immediately
task.then(function(result) {
    print(result[0] + "\n")
})
```

…or from inside another async function:

```squirrel
async function main() {
    local result = await load_file("/etc/hostname")
    print(result[0] + "\n")
}
```

### Waiting inside a helper

Use `async function` when callers need a Task they can start, cancel, or combine with other work. A private helper that always runs inside an async operation can use `sqgi.wait(task)` to pause the caller directly. This saves a separate coroutine, Task and main loop callback for the helper.

```squirrel
local function readChunk(input) {
    local bytes = sqgi.wait(input.read_bytes_async(4096, 0))
    return bytes.get_data()
}

async function readPrefix(input) {
    local data = readChunk(input)
    if (data.len() == 0) throw "empty input"
    return data
}
```

The caller resumes when the input Task settles. A rejection throws at the wait site. A settled Task returns or throws immediately. The helper has no independent cancellation handle. Use the input Task to cancel the I/O. Code following the helper runs in the same turn as its return.

`sqgi.wait` accepts exactly one Task. It rejects calls from the top level, a manually managed `newthread`, or across a native callback such as `array.map`. Use `await` for ordinary async calls and `sqgi.sleep(ms)` for a timer Task.

### Sharing a stack on direct awaits

For an async helper that is usually awaited immediately, `sqgi.inline_async(fn)` returns a new function that can run on its caller's coroutine. It leaves the original function unchanged. Use it when a caller can continue as soon as the helper returns.

```squirrel
local read = sqgi.inline_async(async function(input) {
    local bytes = await input.read_bytes_async(4096, 0)
    return bytes.get_data()
})

async function readPair(left, right) {
    local pending = read(left)     // Starts a separate Task.
    local data = await read(right) // Can share this coroutine.
    return [await pending, data]
}
```

An ordinary call still starts a Task. Store it first when you need to start several operations, register a continuation, or cancel an individual operation. Directly awaiting the returned function lets SQGI skip the intermediate Task and its extra main loop turn. The underlying I/O still suspends and resumes through GLib. An error propagates to the caller's `try` block, and the return value passes through exactly once, even when it is an integer or a Task.

A helper can also forward the call directly to a waiting caller. For example, with `function fetch(input) { return read(input) }`, the expression `await fetch(stream)` can share the caller’s stack. A helper that stores the Task, inspects it, or handles exceptions around the call still receives a separate Task.

The optimization requires the standard `await` operation. SQGI uses the actual method selected at runtime, so an override keeps its own behavior. With a debug hook, a custom await handler, or a call through native code, SQGI may create a separate Task. Avoid depending on the precise number of event loop turns between the helper and its caller.

### Driving the main loop

Async only progresses when GLib's main loop is running. The shape of most async programs is:

```squirrel
local GLib = import("GLib")
local loop = GLib.MainLoop.new(null, false)

async function run() {
    // your async logic here
    loop.quit()
}

run().catch(function(e) {
    print("error: " + e + "\n")
    loop.quit()
})

loop.run()
```

We'll see this skeleton repeatedly.

## 9.4 Auto-async wrappers for GIO

Any GI method named `foo_async` paired with a `foo_finish` automatically gets exposed as a Task-returning method (`foo_async` will return a task). This means you can `await` GIO operations directly:

```squirrel
local Gio = import("Gio")
local f = Gio.File.new_for_path("/etc/hostname")
local result = await f.load_contents_async(null)
// result is [contents, etag]
```

Under the hood, this calls `sqgi.gio_async(initiator, finisher)` with the right pair. Cancellation works through a `Gio.Cancellable` the wrapper allocates for you.

If you ever need to wrap an async/finish pair manually:

```squirrel
local task = sqgi.gio_async(
    @(cancellable, cb) f.load_contents_async(cancellable, cb),
    @(res) f.load_contents_finish(res)
)
local result = await task
```

### Reading binary strings

`Gio.InputStream.read_string_async(count, priority = 0)` returns a Task for one read of up to `count` bytes. Use a positive integer for the count. The result is a Squirrel string that preserves NULs and arbitrary bytes. An empty string means EOF. A short read can happen while more data is on the way.

```squirrel
async function copyInput(input, consume) {
    while (true) {
        local data = await input.read_string_async(16384)
        if (!data.len()) break
        consume(data)
    }
}
```

The task owns a `Gio.Cancellable`. Call `task.cancel(reason)` to reject the wait and request cancellation. GIO may still be finishing the read when the wait ends. Wait until `input.has_pending()` is false before reusing the stream. GIO errors, including a second concurrent read, reject the task with `sqgi.GError`.

On the default main context, pollable socket reads of up to 64 KiB can wait without reserving a data buffer per connection. The VM keeps one reusable buffer for ready sockets and copies the bytes into each result. Reads above that size and reads handled by GIO's asynchronous API reserve their own buffer until completion.

Use `read_bytes_async` when the consumer needs a `GLib.Bytes` object. To support older SQGI versions, check `"read_string_async" in input`.

### Small nonblocking writes

`Gio.OutputStream.try_write(data, cancellable = null)` attempts one write without waiting for the stream. It accepts a binary Squirrel string or an owned `GLib.Bytes` such as the result of `GLib.Bytes.new`. It returns a byte count immediately. A zero count means that the data was empty, the stream cannot be polled, or the write would block. Switch to an asynchronous write when there is data left. Other GIO errors, including cancellation and an already pending write, throw `sqgi.GError`.

This helper sends one short message. It handles partial writes and works with older SQGI versions too.

```squirrel
local GLib = import("GLib")
async function sendMessage(output, data) {
    local bytes = GLib.Bytes.new(data)
    local pos = "try_write" in output ? output.try_write(bytes) : 0
    while (pos < data.len()) {
        if (pos) bytes = GLib.Bytes.new(data.slice(pos))
        local n = await output.write_bytes_async(bytes, 0)
        if (n <= 0) throw "write made no progress"
        pos += n
    }
}
```

Keep the same buffer and length when retrying a blocked TLS write. The example only creates a new buffer after a successful prefix. A successful immediate write can complete the helper without suspending. For a continuous producer, keep using asynchronous writes so other tasks can run.

## 9.5 `sqgi.sleep`

```squirrel
async function tick(n) {
    for (local i = 0; i < n; i++) {
        print(i + "\n")
        await sqgi.sleep(500)  // pause 500 ms; resolves with elapsed ms
    }
}
```

`sqgi.sleep(ms)` returns a task that resolves with the elapsed milliseconds (close to `ms` but not exact, since the main loop scheduled it).

## 9.6 Combinators

### `sqgi.all` — wait for everything

```squirrel
local results = await sqgi.all([
    load_file("/etc/hostname"),
    load_file("/etc/os-release"),
    sqgi.sleep(100),
])
// results[0], results[1], results[2]
```

If any task rejects, `sqgi.all` rejects with that error.

### `sqgi.race` — first one wins

```squirrel
local winner = await sqgi.race([
    slow_network_request(),
    sqgi.sleep(2000),    // timeout
])
```

This is the canonical pattern for "do X, but give up after 2 seconds". Whichever task settles first determines the result.

## 9.7 Creating your own tasks

When no GIO call matches what you need, build a task manually:

```squirrel
function wait_for_button(button) {
    local task = sqgi.Task()
    local id
    id = button.connect("clicked", function(self) {
        button.disconnect(id)
        task.resolve(true)
    })
    return task
}

async function ask_user(button) {
    await wait_for_button(button)
    print("clicked!\n")
}
```

Notice the pattern:

1. Create a task.
2. Set up the trigger (signal connection, file watch, whatever).
3. In the callback, disconnect/cleanup, then `task.resolve(value)` or `task.reject(error)`.
4. Return the task to the caller, who awaits it.

## 9.8 Cancellation

Long-running operations should be cancellable. SQGI models cancellation as **a special kind of rejection** with a known shape.

### Cancelling

```squirrel
local task = load_file("/var/log/big.log")
task.cancel("user pressed escape")
```

`cancel(reason)` does two things:

1. Triggers the underlying `Gio.Cancellable`, if any (so the C side stops as soon as it can).
2. Rejects the task with `{ __cancelled = true, reason = "user pressed escape" }`.

### Handling cancellation

The pattern from chapter 6 applies:

```squirrel
async function attempt() {
    try {
        await long_op()
    } catch (e) {
        if (typeof(e) == "table" && ("__cancelled" in e) && e.__cancelled) {
            print("cancelled: " + e.reason + "\n")
            return null
        }
        throw e
    }
}
```

### Combining with `sqgi.race`

`race` plus `cancel` is a clean way to add timeouts:

```squirrel
async function with_timeout(task, ms) {
    local timer = sqgi.sleep(ms)
    local winner = await sqgi.race([task, timer])
    // If the timer won, the original task is still running. Cancel it.
    if (winner == ms || winner.tointeger() == ms) {
        task.cancel("timeout")
        throw "timeout"
    }
    return winner
}
```

Note: this leaks slightly because if `task` wins, the timer is still scheduled. In real code you'd cancel the loser explicitly.

## 9.9 A complete async demo

```squirrel
local GLib = import("GLib")
local Gio  = import("Gio")

async function load_summary(paths) {
    local tasks = []
    foreach (p in paths) {
        tasks.append(load_one(p))
    }
    return await sqgi.all(tasks)
}

async function load_one(path) {
    local f = Gio.File.new_for_path(path)
    try {
        local r = await f.load_contents_async(null)
        return { path = path, ok = true, bytes = r[0].len() }
    } catch (e) {
        return { path = path, ok = false, error = e.tostring() }
    }
}

local loop = GLib.MainLoop.new(null, false)
load_summary(["/etc/hostname", "/etc/os-release", "/no/such/file"])
    .then(function(results) {
        foreach (r in results) print(r.path + " ok=" + r.ok + "\n")
        loop.quit()
    })
    .catch(function(e) {
        print("fatal: " + e + "\n")
        loop.quit()
    })

loop.run()
```

Key takeaways:

- `load_summary` and `load_one` are both `async`, so calling them yields tasks.
- Each `load_one` catches its own errors so a single failure doesn't kill `sqgi.all`.
- The main script wires up `then`/`catch` and runs the loop.

## 9.10 Common mistakes

| Mistake | Symptom | Fix |
|---|---|---|
| Using `await` outside an `async` function | Compile error | Make the enclosing function `async` |
| Forgetting to run the main loop | Script exits immediately | Add `loop.run()` |
| Swallowing rejection (`task.then(...)` with no `.catch`) | Silent failure | Always add `.catch(...)` at the top level |
| Re-using a resolved task | Always returns the same value | Tasks are one-shot; create a new one |
| Not cancelling the loser in a `race` | Resource leak | Track and cancel explicitly |

## 9.11 Exercises

1. Write `delay(ms, value)` that returns a task resolving with `value` after `ms`.
2. Build `with_timeout(task, ms)` that rejects with `"timeout"` if `task` doesn't settle in time.
3. Reimplement `sqgi.all` using only `sqgi.Task`, `then`, `catch` (for understanding).
4. Read `demo/gio/run.nut` and identify every Task in flight.

## 9.12 What's next

Chapter 10 zooms out to the runtime context: main loops, threading rules, and how events get scheduled in SQGI.
