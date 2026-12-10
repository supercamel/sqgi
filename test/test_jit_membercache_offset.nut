// Regression test: sqjit_llvm_general must index p->_membercache via
// p->MemberCacheAt(ip) rather than raw bytecode ip. When a proto has many
// _OP_GETK sites, raw ip < _membercache.size() can alias an unrelated site's
// cached field index on a cold branch, reading the wrong field from an instance.

class Record {
    f0 = null
    f1 = null
    f2 = null
    f3 = null
    f4 = null
    f5 = null
    f6 = null
    f7 = null
    f8 = null
    wind = 0
    sign = 1
    constructor(w, s) {
        this.wind = w
        this.sign = s
    }
}

// Create a function with >20 _OP_GETK sites so _membercache.size() > ip of a
// cold branch's _OP_GETK. The cold branch (flag == true) is never taken during
// warmup, so its feedback site is empty and the compiler falls back to
// MemberCacheAt(ip).
function check_cold_getk(r, flag) {
    local s = 0
    if (r.f0 != null) s += 1
    if (r.f1 != null) s += 1
    if (r.f2 != null) s += 1
    if (r.f3 != null) s += 1
    if (r.f4 != null) s += 1
    if (r.f5 != null) s += 1
    if (r.f6 != null) s += 1
    if (r.f7 != null) s += 1
    if (r.f8 != null) s += 1
    if (flag) {
        // Cold during warmup: reading r.wind must read `wind` (integer), not
        // an earlier field (null) via mis-indexed _membercache[ip].
        return -r.wind + r.sign
    }
    return s + r.wind + r.sign + r.wind + r.sign + r.wind + r.sign
}

local rec = Record(-3, 1)
for (local i = 0; i < 12000; i++) {
    local v = check_cold_getk(rec, false)
    if (v != -6) throw "warmup mismatch: " + v
}
local cold = check_cold_getk(rec, true)
if (cold != 4) throw "cold branch mismatch: expected 4, got " + cold
print("jit membercache offset test passed\n")
