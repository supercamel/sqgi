// Keep the previous allocation alive across the next visit to the same site.
function retain_previous(n) {
    local previous = [-1, -2], total = 0
    for (local i=0; i<n; ++i) {
        local next = [i, i+3]
        total += previous[0] * 7 + next[1]
        previous = next
    }
    return total + previous[1]
}

// A read before the resize cannot supply the address or length afterwards.
function resize_alias(n, x) {
    local a = [x], alias = a, acc = 0.25
    for (local i=0; i<n; ++i) {
        local before = a[i]
        alias.append(before * 0.5 + i)
        acc += a[i+1] - before
    }
    local last = alias.pop()
    return acc + last - a[n-1]
}

function switch_buffers(n) {
    local left = [3, 2], right = [7, 9], selected = left
    local sum = 0
    for (local i=0; i<n; ++i) {
        sum += selected[1]
        selected = (i & 2) ? right : left
        local old = selected[0]++
        selected[1] -= old
        sum -= selected[1]
    }
    return sum + left[0] + right[0]
}

function signed_updates(n, divisor) {
    local slots = array(2, -3)
    slots[0] *= n
    slots[1] += n
    return (slots[0] / divisor) + (slots[1] % divisor)
}

function read_after_pop(k) {
    local values = [12, 35], view = values
    local first = values[1]
    view.pop()
    return first + values[k]
}

function empty_pop(n) {
    local values = array(n, 7)
    local value = values.pop()
    return value + values.len()
}

foreach (n in [1, 2, 15, 16, 17, 32, 65, 129, 4099]) {
    printf("VALUE %d %d %d %d\n", n, retain_previous(n), switch_buffers(n), castf2i(resize_alias(n, -1.25)))
    foreach (d in [2, -3, -1, 0]) {
        try {
            local value = signed_updates(n, d)
            printf("VALUE %d %d %d\n", n, d, value)
        } catch(e) {
            printf("VALUE div %d %d %s\n", n, d, e)
        }
    }
}
foreach (k in [0, 0, 1, -1, 0]) {
    try {
        local value = read_after_pop(k)
        printf("VALUE read %d %d\n", k, value)
    } catch(e) {
        printf("VALUE read %d %s\n", k, e)
    }
}
foreach (n in [3, 1, 0, 2]) {
    try {
        local value = empty_pop(n)
        printf("VALUE pop %d %d\n", n, value)
    } catch(e) {
        printf("VALUE pop %d %s\n", n, e)
    }
}

function previous_fill(n) {
    local prev = array(2, -2), sum = 0
    for (local i=0; i<n; ++i) {
        local current = array(2, i)
        sum += prev[0] * 3 + current[1]
        prev = current
    }
    return sum
}
foreach (n in [1, 2, 7, 31, 65])
    printf("VALUE filled %d %d\n", n, previous_fill(n))

// Float equality, ordering and truth have different rules for signed zero
// and unordered pairs. Exercise each rule with values read through an alias.
function array_order(x, y) {
    local values = [x, y], alias = values
    local bits = 0
    if (alias[0]) bits += 1
    if (values[0] <= alias[1]) bits += 2
    if (values[0] > alias[1]) bits += 4
    if (alias[0] == values[1]) bits += 8
    if (alias[0] >= 0) bits += 16
    if (values[0] < 1) bits += 32
    if (alias[1] != 0.5) bits += 64
    alias[0] += y
    values[0] *= -0.25
    if (-alias[0] <= 0.5) bits += 128
    return bits
}
local z = 0.0, inf = 1.0 / z
local inputs = [-inf, -1.0, -z, z, 0.5, inf, casti2f(0x7ff8000000000000), casti2f(0x7ff800000000abcd)]
foreach (x in inputs) foreach (y in inputs)
    printf("VALUE order %d %d %d\n", castf2i(x), castf2i(y), array_order(x,y))
