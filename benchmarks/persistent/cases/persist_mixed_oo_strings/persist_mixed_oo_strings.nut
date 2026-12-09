class PersistRecord {
    name = ""
    tag = ""
    count = 0
    score = 0
    constructor(name, tag, score) {
        this.name = name; this.tag = tag; this.count = 0; this.score = score
    }
    function bump(delta) {
        this.count = this.count + 1
        this.score = (this.score + delta * 3 + this.count) & 0x3fffffff
        return this.name + ":" + this.count.tostring()
    }
}

class PersistLogger {
    records = null
    totals = null
    constructor() {
        this.records = [
            PersistRecord("alpha", "a", 10),
            PersistRecord("beta", "b", 20),
            PersistRecord("gamma", "a", 30),
            PersistRecord("delta", "c", 40),
            PersistRecord("eps", "b", 50),
            PersistRecord("zeta", "c", 60),
            PersistRecord("eta", "a", 70),
            PersistRecord("theta", "b", 80)
        ]
        this.totals = { a = 0, b = 0, c = 0 }
    }
    function process(i) {
        local rec = this.records[i & 7]
        local label = rec.bump((i & 15) + 1)
        local t = rec.tag
        local prev = this.totals[t]
        local nv = (prev + label.len() + rec.score) & 0x3fffffff
        this.totals[t] = nv
        return nv
    }
}

function persist_mixed_oo_strings_setup() { return PersistLogger() }
function persist_mixed_oo_strings_step(logger, i) { return logger.process(i) }
