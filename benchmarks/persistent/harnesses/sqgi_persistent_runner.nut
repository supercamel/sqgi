// Persistent-state / escaping-object SQGI benchmark harness.
// Allocates long-lived heap objects via <name>_setup() outside the timed loop
// and mutates them across n calls to <name>_step(state, i).
local GLib = import("GLib", "2.0")

local function path_dirname(p) {
    local i = p.len() - 1
    while (i >= 0 && p[i] != '/' && p[i] != '\\') i--
    return i >= 0 ? p.slice(0, i) : "."
}

local function load_manifest() {
    local script = getstackinfos(1).src
    local dir = path_dirname(script)
    local candidates = [dir + "/..", "benchmarks/persistent", "../benchmarks/persistent"]
    foreach (c in candidates) {
        try {
            local raw = GLib.file_get_contents(c + "/manifest.json")
            local text = typeof raw == "array" ? raw[1] : raw
            if (typeof text == "string" && text.len() > 0) {
                return { root = c, manifest = sqgi.json.parse(text) }
            }
        } catch (e) {}
    }
    throw "unable to locate benchmarks/persistent/manifest.json"
}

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

local loaded = load_manifest()
local bench_root = loaded.root
local manifest = loaded.manifest
local only_case = parse_arg_str("--case=", "")
local iterations = parse_arg_int("--iterations=", 20000)
local warmups = parse_arg_int("--warmups=", 5)
local skip_check = false
foreach (arg in vargv) { if (arg == "--no-check") skip_check = true }

local selected = []
foreach (c in manifest.cases) {
    if (only_case == "" || only_case == c.name) {
        dofile(bench_root + "/cases/" + c.name + "/" + c.name + ".nut")
        selected.append(c)
    }
}
if (selected.len() == 0) throw "unknown persistent benchmark case: " + only_case

local root = getroottable()
if (!skip_check) {
    foreach (k in selected) {
        local setup_fn = root[k.name + "_setup"]
        local step_fn = root[k.name + "_step"]
        local st = setup_fn()
        local actual = k.is_float ? run_persist_float_loop(st, step_fn, k.check_n) : run_persist_int_loop(st, step_fn, k.check_n)
        local diff = actual - k.expected
        if (diff < 0) diff = -diff
        if (diff > k.epsilon) {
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
