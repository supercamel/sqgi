// A nullable field is both a store result and a method receiver. The catch
// reads all links and counters to detect replay of a partially completed trip.
class LinkTarget {
    value = 9
    function read() { return this.value }
}
class LinkOwner {
    next = null
    saved = null
    empty = null
    visits = 0
    stop = 0
    constructor(stop) {
        this.next = LinkTarget()
        this.saved = this.next
        this.stop = stop
    }
    function step(i) {
        local selected = (i == this.stop) ? this.empty : this.saved
        local result = (this.next = selected)
        this.visits = this.visits + 1
        return result.read()
    }
    function write(i) {
        local selected = (i == this.stop) ? this.empty : this.saved
        this.next = selected
        this.visits = this.visits + 1
        this.next.value = i
        return this.next.value
    }
}
function read_links(owner, n) {
    local total = 0
    for (local i = 0; i < n; ++i) total += owner.step(i)
    return total
}
function write_links(owner, n) {
    local total = 0
    for (local i = 0; i < n; ++i) total += owner.write(i)
    return total
}
foreach (stop in [-1, 5, 2047, 4098, 0, -1]) {
    foreach (run in [read_links, write_links]) {
        local owner = LinkOwner(stop)
        local res = "none"
        try { res = run(owner, 4099) } catch (e) { res = e }
        print(format("VALUE %d %s %d %d %d %d\n", stop, res.tostring(), owner.visits,
                     owner.next == null ? 1 : 0, owner.next == owner.saved ? 1 : 0, owner.saved.value))
    }
}

// The join also has to distinguish two different kinds of raw pointer.
class LinkChoices {
    token = null
    row = null
    constructor() {
        this.token = LinkTarget()
        this.row = { value = 47 }
    }
    function pick(flag) {
        local target = flag ? this.row : this.token
        return target.value
    }
    function other(flag) {
        local target = flag ? this.token : this.row
        return target.value
    }
}
local choices = LinkChoices()
foreach (flag in [true, false, false, true])
    print(format("VALUE join %d %d\n", choices.pick(flag), choices.other(flag)))
