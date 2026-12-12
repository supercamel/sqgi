// Persistent-state / escaping-object SQGI benchmark harness.
// Allocates long-lived heap objects via <name>_setup() outside the timed loop
// and mutates them across n calls to <name>_step(state, i).
local GLib = import("GLib", "2.0")

local function parse_arg_int(prefix, dflt) {
    foreach (arg in vargv) {
        if (arg.len() > prefix.len() && arg.slice(0, prefix.len()) == prefix) {
            return arg.slice(prefix.len()).tointeger()
        }
    }
    return dflt
}

local function parse_arg_str(prefix, dflt) {
    foreach (arg in vargv) {
        if (arg.len() > prefix.len() && arg.slice(0, prefix.len()) == prefix) {
            return arg.slice(prefix.len())
        }
    }
    return dflt
}

function run_persist_int_loop(state, step_fn, n) {
    local total = 0
    for (local i = 0; i < n; i++) {
        total = (total + step_fn(state, i)) & 0x3fffffff
    }
    return total
}

function run_persist_float_loop(state, step_fn, n) {
    local total = 0.0
    for (local i = 0; i < n; i++) {
        total = total + step_fn(state, i)
    }
    return total
}

local only_case = parse_arg_str("--case=", "")
local iterations = parse_arg_int("--iterations=", 20000)
local warmups = parse_arg_int("--warmups=", 5)
local skip_check = false
foreach (arg in vargv) { if (arg == "--no-check") skip_check = true }

local dir = GLib.path_get_dirname(getstackinfos(1).src)
local load_cases = dofile(dir + "/../../harnesses/load_cases.nut")
local selected = load_cases(dir + "/..", only_case)

local root = getroottable()
if (!skip_check) {
    foreach (k in selected) {
        local setup_fn = root[k.name + "_setup"]
        local step_fn = root[k.name + "_step"]
        local st = setup_fn()
        local actual = k.is_float ? run_persist_float_loop(st, step_fn, k.check_n) : run_persist_int_loop(st, step_fn, k.check_n)
        local diff = actual - k.expected
        if (diff < 0) diff = -diff
        if (!(diff <= k.epsilon)) {
            throw format("[FAIL] %s got %.10g expected %.10g", k.name, actual.tofloat(), k.expected.tofloat())
        }
    }
}

local sink = 0.0
foreach (k in selected) {
    local setup_fn = root[k.name + "_setup"]
    local step_fn = root[k.name + "_step"]
    local n = iterations * k.scale
    for (local w = 0; w < warmups; w++) {
        local ws = setup_fn()
        sink += (k.is_float ? run_persist_float_loop(ws, step_fn, n) : run_persist_int_loop(ws, step_fn, n)).tofloat()
    }
    local st = setup_fn()
    local t0 = GLib.get_monotonic_time()
    local checksum = k.is_float ? run_persist_float_loop(st, step_fn, n) : run_persist_int_loop(st, step_fn, n)
    local dt = GLib.get_monotonic_time() - t0
    if (k.is_float) {
        print(format("BENCH\t%s\t%d\t%.9f\t%.15g\n", k.name, n, dt.tofloat() / n.tofloat(), checksum))
    } else {
        print(format("BENCH\t%s\t%d\t%.9f\t%d\n", k.name, n, dt.tofloat() / n.tofloat(), checksum))
    }
}
print(format("SINK\t%.15g\n", sink))
