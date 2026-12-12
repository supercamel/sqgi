// The last callback at a shared header can stay fixed while an earlier
// callback changes. Both identities affect the result and the write count.
class Reading {
    hits = 0
    scale = 2
}

function add_one(a, k) {
    a.hits += 1
    return a.hits + k
}
function add_four(a, k) {
    a.hits += 4
    return a.hits - k
}
function odd_weight(a, k) {
    if ((k & 1) != 0) a.hits = a.hits + 1
    return a.hits + k
}
function even_weight(a, k) {
    if ((k & 1) == 0) a.hits = a.hits + 4
    return a.hits - k
}
function scale_weight(a, k) { return a.scale + k }
function fixed_weight(a, k) { return k + 2 }

function sample_pair(a, read, weight, n) {
    local sum = 0
    for (local i = 0; i < n; ++i) sum += read(a, i) * weight(a, i)
    return sum
}
function sample_conditional(a, read, weight, n) {
    local sum = 0
    for (local i = 0; i < n; ++i) sum += read(a, i) * weight(a, i)
    return sum
}

local a = Reading(), b = Reading()
for (local k = 0; k < 4; ++k) {
    local x = sample_pair(a, k == 1 ? add_four : add_one, scale_weight, 1024)
    local y = sample_conditional(b, k == 1 ? even_weight : odd_weight, fixed_weight, 1024)
    printf("VALUE %d %d %d %d %d\n", k, x, a.hits, y, b.hits)
}
