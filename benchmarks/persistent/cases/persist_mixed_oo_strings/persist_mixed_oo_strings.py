class PersistRecord:
    __slots__ = ("name", "tag", "count", "score")
    def __init__(self, name, tag, score):
        self.name = name; self.tag = tag; self.count = 0; self.score = score
    def bump(self, delta):
        self.count += 1
        self.score = (self.score + delta * 3 + self.count) & 0x3fffffff
        return self.name + ":" + str(self.count)

class PersistLogger:
    __slots__ = ("records", "totals")
    def __init__(self):
        self.records = [
            PersistRecord("alpha", "a", 10),
            PersistRecord("beta", "b", 20),
            PersistRecord("gamma", "a", 30),
            PersistRecord("delta", "c", 40),
            PersistRecord("eps", "b", 50),
            PersistRecord("zeta", "c", 60),
            PersistRecord("eta", "a", 70),
            PersistRecord("theta", "b", 80),
        ]
        self.totals = {"a": 0, "b": 0, "c": 0}
    def process(self, i):
        rec = self.records[i & 7]
        label = rec.bump((i & 15) + 1)
        t = rec.tag
        nv = (self.totals[t] + len(label) + rec.score) & 0x3fffffff
        self.totals[t] = nv
        return nv

def persist_mixed_oo_strings_setup(): return PersistLogger()
def persist_mixed_oo_strings_step(logger, i): return logger.process(i)
