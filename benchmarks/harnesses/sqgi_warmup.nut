// Measure the first full-sized invocation before any correctness probes.
// The Python driver checks every result against a separate interpreter run.
local GLib = import("GLib", "2.0")
local iterations = vargv[0].tointeger()
local passes = vargv[1].tointeger()
local selected = vargv[2]
local kernel_set = vargv.len() > 3 ? vargv[3] : "all"
local dir = GLib.path_get_dirname(getstackinfos(1).src)
local load_cases = dofile(dir + "/load_cases.nut")
local cases = load_cases(dir + "/..", selected == "*" ? "" : selected, kernel_set)
local root = getroottable()
for (local pass = 0; pass < passes; ++pass) {
    foreach (c in cases) {
        local fn = root[c.name + "_kernel"]
        local n = iterations * c.scale
        local start = GLib.get_monotonic_time()
        local result = fn(n)
        local us = GLib.get_monotonic_time() - start
        local value = typeof result == "float" ? format("%.17g", result) : result.tostring()
        print(format("CALL\t%d\t%s\t%d\t%d\t%s\n", pass, c.name, n, us, value))
    }
}
