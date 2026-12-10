local GLib = import("GLib")
local m = import("async_parallel.sqk")
local D = import("support.nut")

local loop = GLib.MainLoop.new(null, false)
local demo_err = null

async function main() {
    local count = 512
    local iterations = 4000 // > 2M loop ticks per worker (no 1M sync cap)

    // One shared read-only weights buffer used concurrently by all 4 worker threads.
    local weights = m.array("f64", count)
    for (local i = 0; i < count; i++) {
        weights.set(i, 0.01)
    }

    local batches = []
    for (local b = 0; b < 4; b++) {
        local samples = m.array("Sample", count)
        for (local i = 0; i < count; i++) {
            samples.set(i, { x = (b + 1).tofloat(), y = (b + 3).tofloat() })
        }
        batches.append(samples)
    }

    // 1. Fan out 4 kernel runs in parallel across worker threads.
    local tasks = []
    foreach (samples in batches) {
        tasks.append(m.process_batch_async(weights, samples, iterations))
    }

    local totals = await sqgi.all(tasks)
    for (local b = 0; b < 4; b++) {
        // Each step conserves (x + y), so total == count * (2*b + 4).
        local expected = count * (2.0 * b + 4.0)
        D.near(totals[b], expected, "parallel batch conservation")
    }

    // 2. Cooperatively cancel an unbounded worker kernel via task.cancel().
    local progress = m.array("i64", 1)
    local job = m.search_until_cancelled_async(progress)
    await sqgi.sleep(15)
    job.cancel("demo timeout")

    local cancelled = false
    try {
        await job
    } catch (e) {
        if (typeof(e) == "table" && ("__cancelled" in e) && e.__cancelled) {
            cancelled = true
        }
    }
    D.check(cancelled, "cooperative cancellation")

    await sqgi.sleep(15)
    D.check(progress.get(0) > 0, "worker ran before cancellation")

    print(format(
        "async parallel: 4 batches x %d iterations completed; cancelled worker after %d ticks\n",
        iterations, progress.get(0)
    ))
}

main()
    .then(function(_) { loop.quit() })
    .catch(function(e) {
        demo_err = e
        loop.quit()
    })

loop.run()
if (demo_err != null) throw demo_err
