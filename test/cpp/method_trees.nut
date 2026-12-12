// Invoked by test_sqjit_method_trees.cpp. Each checkpoint names the method
// being measured, the step, and pairs of observed and expected scalar values.
// Change the path after warmup, then return to the original path.
local span = vargv[0]
function inputAt(i, span) {
    local magnitude = 1.0 + (i % 7) * 0.25
    return i >= span && i < 2 * span ? -magnitude : magnitude
}

class Nested {
    bias = 0.0
    visits = 0.0
    running = 0.0
    up = 0.0
    down = 0.0
    constructor(b) { this.bias = b }
    function shift(x) { return x + this.bias }
    function scale(x) { return this.shift(x) * 2.0 }
    function normalize(x) { return this.scale(x) + this.bias * 0.5 }
    function N01_chain(x) { return this.normalize(this.scale(x + 1.0)) - this.bias }
    function N02_locals(x) {
        local saved = x * 3.0 - this.bias
        local a = this.scale(x)
        local b = this.scale(a - saved)
        return saved + a - b
    }
    function visit(x) {
        this.visits += 1.0
        return this.scale(x) + this.visits
    }
    function N03_receiver(other, x) {
        local y = other.visit(this.shift(x))
        return y - this.bias
    }
    function add(x) { this.running += x; return this.running }
    function N04_repeated(x) {
        this.running = 0.0
        local a = this.add(x)
        local b = this.add(2.0 * x)
        local c = this.add(4.0)
        return 16.0 * a + 4.0 * b + c
    }
    function positive(x) { this.up += 1.0; return this.scale(x) }
    function negative(x) { this.down += 1.0; return this.scale(-x) + 1.0 }
    function N05_conditional(x) {
        local y = x < 0.0 ? this.negative(x) : this.positive(x)
        return this.scale(y)
    }
}

function nestedCases(span) {
    local host = Nested(3.0), other = Nested(11.0)
    local up = 0.0, down = 0.0
    for (local i = 0; i < 3 * span; ++i) {
        local x = inputAt(i, span)
        checkpoint(Nested.N01_chain, i, host.N01_chain(x), 4.0 * x + 20.5)
        checkpoint(Nested.N02_locals, i, host.N02_locals(x), 7.0 * x - 21.0)
        checkpoint(Nested.N03_receiver, i, host.N03_receiver(other, x), 2.0 * x + 26.0 + i,
                   host.visits, 0.0, other.visits, i + 1.0)
        checkpoint(Nested.N04_repeated, i, host.N04_repeated(x), 31.0 * x + 4.0,
                   host.running, 3.0 * x + 4.0)
        if (x < 0.0) down += 1.0
        else up += 1.0
        checkpoint(Nested.N05_conditional, i, host.N05_conditional(x),
                   x < 0.0 ? 20.0 - 4.0 * x : 18.0 + 4.0 * x, host.up, up, host.down, down)
    }
}

class Pair {
    a = 0.0
    b = 0.0
    constructor(a, b) { this.a = a; this.b = b }
    function shift(x) { return Pair(this.a + x, this.b - x) }
    function score() { return 2.0 * this.a - this.b }
}

class Temporaries {
    left = null
    right = null
    constructor() {
        this.left = Pair(0.0, 0.0)
        this.right = Pair(0.0, 0.0)
    }
    function make(x) { return Pair(x + 1.0, x * 3.0) }
    function T01_short(x) { return this.make(x).score() + x * 2.0 }
    function T02_chain(x) { return this.make(x).shift(x).shift(3.0).score() }
    function T03_escape(x) { return this.make(x).shift(2.0) }
    function T04_retain(x) {
        this.left = this.make(x)
        this.right = this.make(-x)
        return this.left.score() + this.right.a
    }
    function T05_shared(x) {
        local p = this.make(x)
        return { first = p, second = p, before = p.score() }
    }
    function T06_distinct(x) {
        return { first = this.make(x), second = this.make(x) }
    }
}

function temporaryCases(span) {
    local obj = Temporaries()
    local previous = null, kept = null, watched = null, saved = 0.0
    for (local i = 0; i < 3 * span; ++i) {
        local x = inputAt(i, span)
        checkpoint(Temporaries.T01_short, i, obj.T01_short(x), x + 2.0)
        checkpoint(Temporaries.T02_chain, i, obj.T02_chain(x), 2.0 * x + 11.0)
        local result = obj.T03_escape(x)
        checkpoint(Temporaries.T03_escape, i, result.a, x + 3.0, result.b, 3.0 * x - 2.0,
                   result != previous, true, previous == null, i == 0,
                   previous == null || previous.a == 99.0, true)
        result.a = 99.0
        previous = result

        // Hold only the second replacement across calls, then release it.
        // The first one's weak reference must expire on replacement.
        if (i == span) {
            kept = obj.right
            saved = kept.a
        }
        if (i == 2 * span) kept = null
        if (i == 2 * span + 1) {
            watched = obj.left.weakref()
            if (watched.ref() != obj.left) throw "T04 missing weak owner"
        }
        local score = obj.T04_retain(x)
        checkpoint(Temporaries.T04_retain, i, score, 3.0 - 2.0 * x, obj.left.a, x + 1.0,
                   obj.right.b, -3.0 * x, kept != null, i >= span && i < 2 * span,
                   kept == null || (kept != obj.right && kept.a == saved), true,
                   watched == null || watched.ref() == null, true)

        local shared = obj.T05_shared(x)
        shared.first.a += 7.0
        checkpoint(Temporaries.T05_shared, i, shared.first == shared.second, true,
                   shared.second.a, x + 8.0, shared.second.b, 3.0 * x, shared.before, 2.0 - x)
        local separate = obj.T06_distinct(x)
        separate.first.a += 7.0
        checkpoint(Temporaries.T06_distinct, i, separate.first != separate.second, true,
                   separate.first.a, x + 8.0, separate.second.a, x + 1.0)
    }
}

class State {
    total = 0.0
    count = 0.0
    gain = 1.0
    cell = null
    constructor() { this.cell = Pair(0.0, 1.0) }
    function S01_accumulate(x) {
        local before = this.total
        this.total += Pair(x + 1.0, x).score()
        return before + this.total
    }
    function weight(x) { return this.gain * x + this.cell.b }
    function S02_inputs(x) {
        local a = this.weight(x)
        local b = this.weight(x + 1.0)
        return a * 2.0 - b + this.weight(x - 1.0)
    }
    function S03_crossing(limit) {
        this.count += 1.0
        local sign = 1.0
        if (this.count > limit && this.count <= limit * 2.0) sign = -1.0
        this.total += this.weight(this.weight(sign))
        return this.total + sign * this.count
    }
    function S04_replace(next, x) {
        local old = this.cell
        this.cell = next
        this.cell.a += x
        return old.score() - this.cell.score()
    }
    function S05_aliases(left, right, x) {
        left.a += x
        right.a -= left.a * 2.0
        return left.score() - right.score()
    }
    function S06_once(x) {
        // Both writes precede the branch that changes after warmup.
        this.count += 1.0
        this.cell.a += x
        if (this.cell.b < 0.0) return this.cell.shift(1.0).score() - this.count
        return this.cell.shift(1.0).score() + this.count
    }
}

function stateCases(span) {
    local acc = State(), inputs = State(), crossing = State(), replace = State()
    local aliases = State(), once = State()
    local left = Pair(1.0, 3.0), right = Pair(5.0, 7.0)
    local total = 0.0, crossed = 0.0, written = 0.0, a = 1.0, b = 5.0
    for (local i = 0; i < 3 * span; ++i) {
        local x = inputAt(i, span)
        local prior = total
        total += x + 2.0
        checkpoint(State.S01_accumulate, i, acc.S01_accumulate(x), prior + total, acc.total, total)

        local scale = 0.5 + (i % 5) * 0.25
        inputs.gain = scale
        inputs.cell.b = i * 0.5
        checkpoint(State.S02_inputs, i, inputs.S02_inputs(x), 2.0 * (x - 1.0) * scale + i)

        local middle = i >= span && i < 2 * span
        crossed += middle ? 1.0 : 3.0
        checkpoint(State.S03_crossing, i, crossing.S03_crossing(span * 1.0),
                   middle ? crossed - (i + 1.0) : crossed + (i + 1.0),
                   crossing.total, crossed, crossing.count, i + 1.0)

        local old = replace.cell, next = Pair(x, 3.0)
        local oldA = old.a, oldB = old.b
        local delta = replace.S04_replace(next, x)
        checkpoint(State.S04_replace, i, delta, 2.0 * oldA - oldB - 4.0 * x + 3.0,
                   replace.cell == next, true, old != next, true, old.a, oldA, old.b, oldB, next.a, 2.0 * x)

        // Distinct -> shared -> distinct. The second write depends on the first.
        a += x
        if (middle) a = -a
        else b -= 2.0 * a
        local diff = aliases.S05_aliases(left, middle ? left : right, x)
        checkpoint(State.S05_aliases, i, diff, middle ? 0.0 : 2.0 * (a - b) + 4.0,
                   left.a, a, right.a, b)

        once.cell.b = middle ? -1.0 : 1.0
        written += x
        checkpoint(State.S06_once, i, once.S06_once(x), 2.0 * written + 3.0 + (middle ? -i : i),
                   once.count, i + 1.0, once.cell.a, written)
    }
}

class Tree {
    visits = 0.0
    posts = 0.0
    total = 0.0

    function f1(x) { return x + 1.0 }
    function f2(x) { return x * 2.0 }
    function f3(x) { return x - 3.0 }
    function f4(x) { return x * 4.0 }
    function f5(x) { return x + 5.0 }
    function f6(x) { return x * 6.0 }
    function f7(x) { return x - 7.0 }
    function f8(x) { return x * 8.0 }

    // Keep an operation pending in each caller while descending.
    function d1(x) { return this.d2(x + 1.0) + 1.0 }
    function d2(x) { return this.d3(x + 2.0) + 2.0 }
    function d3(x) { return this.d4(x + 3.0) + 3.0 }
    function d4(x) { return this.d5(x + 4.0) + 4.0 }
    function d5(x) { return this.d6(x + 5.0) + 5.0 }
    function d6(x) { return this.d7(x + 6.0) + 6.0 }
    function d7(x) { return this.d8(x + 7.0) + 7.0 }
    function d8(x) { return this.f2(x + 8.0) + 8.0 }
    function L01_depth(x) { return this.d1(x) + 1.0 }
    function L02_breadth(x) {
        return this.f1(x) + this.f2(x) + this.f3(x) + this.f4(x) +
               this.f5(x) + this.f6(x) + this.f7(x) + this.f8(x)
    }

    function q1(x) { return this.f1(x) + this.f2(x) }
    function q2(x) { return this.f3(x) - this.f4(x) }
    function q3(x) { return this.f5(x) + this.f6(x) }
    function q4(x) { return this.f7(x) - this.f8(x) }
    function left(x) { return this.q1(x) - 2.0 * this.q2(x) }
    function right(x) { return this.q3(x) + 3.0 * this.q4(x) }
    function L03_balanced(x) { return 2.0 * this.left(x) - this.right(x) }

    function pick(x) { this.visits += 1.0; return x + this.visits }
    function first(x) { return 2.0 * this.pick(x) + this.pick(x + 1.0) }
    function second(x) { return this.pick(x * 2.0) - this.pick(x * 3.0) }
    function L04_shared(x) { return this.first(x) + this.second(x) }

    function low(x) { return Pair(this.q1(x), this.q2(x)).shift(x) }
    function high(x) { return Pair(this.q3(x), this.q4(x)).shift(-x) }
    function combine(x) {
        local a = this.low(x), b = this.high(x)
        return Pair(a.a + b.b, a.b + b.a)
    }
    function L05_temporary(x) { return this.combine(x).score() }

    function post(x) { this.posts += 1.0; this.total += x; return this.total }
    function postLeft(x) { this.post(this.q1(x)); return this.post(-this.q2(x)) }
    function postRight(x) { this.post(this.q3(x)); return this.post(-this.q4(x)) }
    function L06_stateful(x) {
        local subtotal = this.postLeft(x)
        return subtotal + 2.0 * this.postRight(x)
    }
}

function treeCases(span) {
    local tree = Tree(), total = 0.0
    for (local i = 0; i < 3 * span; ++i) {
        local x = inputAt(i, span)
        checkpoint(Tree.L01_depth, i, tree.L01_depth(x), 2.0 * x + 109.0)
        checkpoint(Tree.L02_breadth, i, tree.L02_breadth(x), 24.0 * x - 4.0)
        checkpoint(Tree.L03_balanced, i, tree.L03_balanced(x), 32.0 * x + 30.0)
        checkpoint(Tree.L04_shared, i, tree.L04_shared(x), 2.0 * x + 12.0 * i + 4.0,
                   tree.visits, 4.0 * (i + 1))
        checkpoint(Tree.L05_temporary, i, tree.L05_temporary(x), -6.0 * x - 14.0)
        local subtotal = total + 6.0 * x + 4.0
        total += 20.0 * x + 16.0
        checkpoint(Tree.L06_stateful, i, tree.L06_stateful(x), subtotal + 2.0 * total,
                   tree.total, total, tree.posts, 4.0 * (i + 1))
    }
}

class Pipeline {
    tree = null
    latest = null
    total = 0.0
    steps = 0.0
    constructor() {
        this.tree = Tree()
        this.latest = Pair(0.0, 0.0)
    }
    function transform(x) {
        local item = this.tree.combine(x)
        return item.shift(x < 0.0 ? 3.0 : 1.0)
    }
    function I01_pipeline(x) {
        this.steps += 1.0
        local prior = this.latest
        this.latest = this.transform(x)
        this.total += this.latest.score() - prior.a
        return { current = this.latest, previous = prior, result = this.total }
    }
}

// Warm through a small caller, then call directly with more live VM slots.
function narrowCaller(p, x) {
    local out = p.I01_pipeline(x)
    return out
}

function pipelineCase(span) {
    local p = Pipeline(), a = 0.0, b = 0.0, total = 0.0
    for (local i = 0; i < 3 * span; ++i) {
        local x = inputAt(i, span), old = p.latest
        local shift = x < 0.0 ? 3.0 : 1.0
        local nextA = -2.0 * x - 6.0 + shift, nextB = 2.0 * x + 2.0 - shift
        total += 2.0 * nextA - nextB - a
        local out = x < 0.0 ? p.I01_pipeline(x) : narrowCaller(p, x)
        checkpoint(Pipeline.I01_pipeline, i, out.result, total, p.total, total, p.steps, i + 1.0,
                   out.previous == old, true, old.a, a, old.b, b, out.current != old, true,
                   out.current == p.latest, true, p.latest.a, nextA, p.latest.b, nextB)
        a = nextA
        b = nextB
    }
}

nestedCases(span)
temporaryCases(span)
stateCases(span)
treeCases(span)
pipelineCase(span)
