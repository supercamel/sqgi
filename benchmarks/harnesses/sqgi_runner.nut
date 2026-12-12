// Consolidated SQGI benchmark & correctness harness.
// Loads individual benchmark sources from benchmarks/cases/<name>/<name>.nut
// according to benchmarks/manifest.json.
local GLib = import("GLib", "2.0")

function check_eq(actual, expected, label) {
    if (actual != expected) {
        throw format("[FAIL] %s got %s expected %s", label, actual.tostring(), expected.tostring())
    }
}

function absf(x) {
    return x < 0.0 ? -x : x
}

function approx(actual, expected, epsilon, label) {
    if (!(absf(actual - expected) <= epsilon)) {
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
local kernel_set = parse_arg_str("--kernel-set=", "all")
local dir = GLib.path_get_dirname(getstackinfos(1).src)
local load_cases = dofile(dir + "/load_cases.nut")
local selected = load_cases(dir + "/..", only_case, kernel_set)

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
