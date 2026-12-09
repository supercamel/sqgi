class PersistRecord {
  constructor(name, tag, score) {
    this.name = name; this.tag = tag; this.count = 0; this.score = score;
  }
  bump(delta) {
    this.count = this.count + 1;
    this.score = (this.score + delta * 3 + this.count) & 0x3fffffff;
    return this.name + ":" + String(this.count);
  }
}

class PersistLogger {
  constructor() {
    this.records = [
      new PersistRecord("alpha", "a", 10),
      new PersistRecord("beta", "b", 20),
      new PersistRecord("gamma", "a", 30),
      new PersistRecord("delta", "c", 40),
      new PersistRecord("eps", "b", 50),
      new PersistRecord("zeta", "c", 60),
      new PersistRecord("eta", "a", 70),
      new PersistRecord("theta", "b", 80)
    ];
    this.totals = { a: 0, b: 0, c: 0 };
  }
  process(i) {
    const rec = this.records[i & 7];
    const label = rec.bump((i & 15) + 1);
    const t = rec.tag;
    const prev = this.totals[t];
    const nv = (prev + label.length + rec.score) & 0x3fffffff;
    this.totals[t] = nv;
    return nv;
  }
}

function persist_mixed_oo_strings_setup() { return new PersistLogger(); }
function persist_mixed_oo_strings_step(logger, i) { return logger.process(i); }
globalThis.persist_mixed_oo_strings_setup = persist_mixed_oo_strings_setup;
globalThis.persist_mixed_oo_strings_step = persist_mixed_oo_strings_step;
