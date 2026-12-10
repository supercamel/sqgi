// Regression test: functions that repeatedly side-exit with unchanged type
// feedback (both root calls and direct JIT-to-JIT calls) must retire their
// native entry promptly instead of side-exiting thousands of times.

function check(cond, msg) {
    if (!cond) throw "test_jit_side_exit_bailout: " + msg
}

// Calling .tostring() on an integer inside a general-tier function triggers a
// repeated side-exit on the same feedback version (the si_query pattern).
function stringify_key(x) {
    return x.tostring()
}

function caller_direct(n) {
    local last = ""
    for (local i = 0; i < n; i++) {
        last = stringify_key(i)
    }
    return last
}

// Root calls: warm up and run many calls.
local root_last = ""
for (local i = 0; i < 200; i++) {
    root_last = stringify_key(i)
}
check(root_last == "199", "root call result mismatch: " + root_last)

// Direct JIT-to-JIT calls: warm up caller_direct and run many calls.
local direct_last = ""
for (local r = 0; r < 20; r++) {
    direct_last = caller_direct(50)
}
check(direct_last == "49", "direct call result mismatch: " + direct_last)

print("test_jit_side_exit_bailout.nut passed\n")
