function make_affine_closure(scale, bias) {
    return function(x) { return x * scale + bias }
}

function apply_sum16(offset, fn) {
    local s = 0
    for (local k = 0; k < 16; k++) {
        s += fn(offset + k)
    }
    return s
}

function closure_map_reduce_kernel(n) {
    local f1 = make_affine_closure(3, 7)
    local f2 = make_affine_closure(5, -2)
    local total = 0
    for (local i = 0; i < n; i++) {
        local fn = (i & 1) == 0 ? f1 : f2
        total += apply_sum16(i % 11, fn)
    }
    return total
}
