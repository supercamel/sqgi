// Equal keys exercise the VM's tie order. Read every position through the
// returned array to detect changes to that order or to the result identity.
class Ranked {
    rank = 0
    id = 0
    constructor(k, i) { this.rank = k; this.id = i }
    function bump() { this.id = this.id + 1 }
}
function rank_order(a, b) {
    return a.rank < b.rank ? -1 : (a.rank > b.rank ? 1 : 0)
}
function reverse_order(a, b) { return b.rank - a.rank }
function sort_ranked(n) {
    local items = []
    for (local i = 0; i < n; ++i) items.append(Ranked((i * 13) & 3, i))
    local sorted = items.sort(rank_order)
    local total = 0
    for (local i = 0; i < n; ++i)
        total = (total * 17 + sorted[i].id + items[i].rank) & 0x3fffffff
    return total
}
function order_values(a, b) { return a - b }
function sort_values(n) {
    local vals = []
    for (local i = 0; i < n; ++i) vals.append((i * 37) & 63)
    vals.sort(order_values)
    local total = 0
    for (local j = 0; j < n; ++j) total = (total * 19 + vals[j]) & 0x3fffffff
    return total
}
function mutate(a, b) {
    a.bump()
    return a.rank - b.rank
}
function sort_mutating(n) {
    local items = []
    for (local i = 0; i < n; ++i) items.append(Ranked((i * 7) & 31, i))
    items.sort(mutate)
    local total = 0
    for (local i = 0; i < n; ++i) total += items[i].id
    return total
}
foreach (n in [8, 0, 1, 2, 3, 31, 32, 33, 193])
    printf("VALUE sorted %d %d %d %d\n", n, sort_ranked(n), sort_values(n), sort_mutating(n))
local saved = rank_order
::rank_order = reverse_order
printf("VALUE replaced %d\n", sort_ranked(31))
::rank_order = saved
printf("VALUE restored %d\n", sort_ranked(31))

// A bad comparator and a missing field must raise the original VM error,
// even when the caller has already used a compiled sort on earlier inputs.
function inconsistent(a, b) { return -1 }
function sort_invalid(n) {
    local items = []
    for (local i = 0; i < n; ++i) items.append(i)
    items.sort(inconsistent)
    return items.len()
}
class Row {
    item = null
    constructor(k, omit) { if (k != omit) this.item = Ranked(k, k) }
}
function row_order(a, b) { return a.item.rank - b.item.rank }
function sort_rows(omit) {
    local items = []
    for (local i = 0; i < 10; ++i) items.append(Row(9 - i, omit))
    items.sort(row_order)
    return items[3].item.rank
}
foreach (n in [1, 6, 0]) {
    try { printf("VALUE inconsistent %d\n", sort_invalid(n)) }
    catch (e) { printf("VALUE inconsistent %s\n", e) }
}
foreach (omit in [-1, -1, 5, 9, -1]) {
    try { printf("VALUE missing %d\n", sort_rows(omit)) }
    catch (e) { printf("VALUE missing %s\n", e) }
}
