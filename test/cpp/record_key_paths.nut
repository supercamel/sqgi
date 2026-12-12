// Vary both the table and the indexed field that supplies its key.
class Pair {
    first = ""
    second = ""
    constructor(left, right) { this.first = left; this.second = right }
}
class Ledger {
    debit = null
    credit = null
    pairs = null
    constructor() {
        this.debit = { hot = 2, cold = 9, idle = 3 }
        this.credit = { idle = 5, hot = 7, cold = 11 }
        this.pairs = [Pair("hot", "cold"), Pair("idle", "cold"),
                      Pair("cold", "hot"), Pair("idle", "idle")]
    }
    function move(i) {
        local p = this.pairs[i & 3]
        this.debit[p.first] += 7
        this.credit[p.first] = (this.credit[p.first] + this.debit[p.second]) % 65521
        this.debit[p.second] -= 1
        return this.debit[p.first] + this.credit[p.first]
    }
}

function post_entries(book, n) {
    local score = 0
    for (local i = 0; i < n; ++i) score += book.move(i)
    return score
}
local book = Ledger()
local spare = book.credit
for (local j = 0; j < 24; ++j) {
    if (j == 4) book.credit = book.debit
    if (j == 7) book.credit = spare
    if (j == 9) book.pairs[3].first = "hot"
    if (j == 12) book.pairs[1] = book.pairs[0]
    if (j == 14) {
        for (local t = 0; t < 32; ++t) book.credit[t] <- t
        book.debit = { cold = -3, hot = 7, idle = 21 }
    }
    if (j == 18) book.credit.cold = 2.5
    if (j == 20) book.credit.cold = 5
    local score = post_entries(book, 48+j)
    printf("VALUE %d %.17g %d %d %d %.17g %.17g %.17g\n", j, score.tofloat(), book.debit.hot,
           book.debit.cold, book.debit.idle, book.credit.hot.tofloat(),
           book.credit.cold.tofloat(), book.credit.idle.tofloat())
}
