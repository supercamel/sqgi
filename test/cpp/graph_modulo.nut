// The written counter distinguishes a rejected plan from a replay after a store.
class Meter {
    visits = 0
    function tick(i) {
        this.visits = this.visits + 1
        return (i * 13 - 101) % 37
    }
}
function sum_residues(m, n, width) {
    local total = 0
    for (local i = 0; i < n; ++i) {
        total += m.tick(i) % width
    }
    return total
}
function varying_width(m, n, width) {
    local total = 0
    for (local i = 0; i < n; ++i) {
        if (i == 1200) width = 0
        total += m.tick(i) % width
    }
    return total
}
function joined_width(m, n) {
    local total = 0
    for (local i = 0; i < n; ++i) {
        local width = i == 1200 ? 0 : 11
        total += m.tick(i) % width
    }
    return total
}
local m = Meter()
foreach (width in [7, 3, 1, -5, 13, 0, 37]) {
    m.visits = 0
    local value = null
    try { value = sum_residues(m, 1537, width) }
    catch (e) { value = e }
    print(format("VALUE sum %d %s %d\n", width, value.tostring(), m.visits))
}
foreach (fn in [varying_width, joined_width]) {
    m.visits = 0
    try {
        if (fn == varying_width) varying_width(m, 1537, 9)
        else joined_width(m, 1537)
    } catch (e) {
        print(format("VALUE zero %s %d\n", e, m.visits))
    }
}

// The receiver of an indexed call is the array containing the closure.
// Lookup of the helper must fall back to the root even for a mixed array.
function fold_sample(total, sample) { return (total + sample) % 101 }
function process_readings(samples, n) {
    local size = samples.len(), total = 0
    for (local i = 0; i < n; ++i)
        total = fold_sample(total, samples[i % size])
    return total
}
local tasks = ["sum", process_readings]
foreach (samples in [[-3, 9, -27], [12], [11, 0, -19, 25, 37]])
    print(format("VALUE readings %d\n", tasks[1](samples, 1537)))
