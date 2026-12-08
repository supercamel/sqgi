// Consolidated SQGI benchmark & correctness harness.
// Loads individual benchmark sources from benchmarks/cases/<name>/<name>.nut
// according to benchmarks/manifest.json.
local GLib = import("GLib", "2.0")

local function path_dirname(p) {
    local i = p.len() - 1
    while (i >= 0 && p[i] != '/' && p[i] != '\\') i--
    return i >= 0 ? p.slice(0, i) : "."
}

local function load_manifest() {
    local script = getstackinfos(1).src
    local dir = path_dirname(script)
    local candidates = [
        dir + "/..",
        "benchmarks",
        "../benchmarks"
    ]
    foreach (c in candidates) {
        try {
            local raw = GLib.file_get_contents(c + "/manifest.json")
            local text = typeof raw == "array" ? raw[1] : raw
            if (typeof text == "string" && text.len() > 0) {
                return { root = c, manifest = sqgi.json.parse(text) }
            }
        } catch (e) {}
    }
    throw "unable to locate benchmarks/manifest.json"
}

local loaded = load_manifest()
local bench_root = loaded.root
local manifest = loaded.manifest

function check_eq(actual, expected, label) {
    if (actual != expected) {
        throw format("[FAIL] %s got %s expected %s", label, actual.tostring(), expected.tostring())
    }
}

function absf(x) {
    return x < 0.0 ? -x : x
}

function approx(actual, expected, epsilon, label) {
    if (absf(actual - expected) > epsilon) {
        throw format("[FAIL] %s got %.10g expected %.10g", label, actual, expected)
    }
}

function parse_arg_int(prefix, dflt) {
    foreach (arg in vargv) {
        if (arg.len() > prefix.len() && arg.slice(0, prefix.len()) == prefix) {
            return arg.slice(prefix.len()).tointeger()
        }
    }
    return dflt
}

function parse_arg_str(prefix, dflt) {
    foreach (arg in vargv) {
        if (arg.len() > prefix.len() && arg.slice(0, prefix.len()) == prefix) {
            return arg.slice(prefix.len())
        }
    }
    return dflt
}

function has_arg(name) {
    foreach (arg in vargv) {
        if (arg == name) return true
    }
    return false
}

local only_case = parse_arg_str("--case=", "")
local selected = []
foreach (c in manifest.cases) {
    if (only_case == "" || only_case == c.name) {
        dofile(bench_root + "/cases/" + c.name + "/" + c.name + ".nut")
        selected.append(c)
    }
}
if (selected.len() == 0) throw "unknown benchmark case: " + only_case

function run_correctness() {
    local root = getroottable()
    foreach (k in selected) {
        local fn = root[k.name + "_kernel"]
        local actual = fn(k.check_n)
        if (k["float"]) {
            approx(actual, k.expected, k.epsilon, k.name + " checksum")
        } else {
            check_eq(actual, k.expected, k.name + " checksum")
        }
    }
}

function bench_one(name, iterations, fn) {
    local warmups = parse_arg_int("--warmups=", 0)
    local warm_checksum = null
    for (local w = 0; w < warmups; w++) warm_checksum = fn(iterations)
    local start_us = GLib.get_monotonic_time()
    local checksum = fn(iterations)
    local elapsed_us = GLib.get_monotonic_time() - start_us
    if (warmups > 0) check_eq(checksum, warm_checksum, name + " warm checksum")
    local per_iter = elapsed_us.tofloat() / iterations.tofloat()
    local checksum_text = typeof checksum == "float" ? format("%.17g", checksum) : checksum.tostring()
    print(format("BENCH\t%s\t%d\t%.6f\t%s\n",
        name, iterations, per_iter, checksum_text))
}

run_correctness()

if (has_arg("--bench")) {
    local iterations = parse_arg_int("--iterations=", 2000)
    local root = getroottable()
    foreach (k in selected) {
        bench_one(k.name, iterations * k.scale, root[k.name + "_kernel"])
    }
} else {
    print("test_jit_perf_correctness.nut passed\n")
}
