class DelegateTable:
    def __init__(self, own, parent=None):
        self._own = own
        self._parent = parent

    def __getattr__(self, k):
        if k in self._own:
            return self._own[k]
        if self._parent is not None:
            return getattr(self._parent, k)
        raise AttributeError(k)


class OoVirtualProps:
    def __init__(self, a, b, c):
        object.__setattr__(self, "_data", [a, b, c])

    def __getattr__(self, k):
        d = object.__getattribute__(self, "_data")
        if k == "x":
            return d[0]
        if k == "y":
            return d[1]
        if k == "z":
            return d[2]
        if k == "sum":
            return d[0] + d[1] + d[2]
        raise AttributeError(k)

    def __setattr__(self, k, v):
        d = object.__getattribute__(self, "_data")
        if k == "x":
            d[0] = v
        elif k == "y":
            d[1] = v
        elif k == "z":
            d[2] = v
        else:
            raise AttributeError(k)


def delegate_proxy_props_kernel(n):
    base_cfg = DelegateTable({"mult": 3, "bias": 7})
    cfg = DelegateTable({"shift": 2}, base_cfg)
    p = OoVirtualProps(1, 2, 3)
    total = 0
    for i in range(n):
        m = cfg.mult
        b = cfg.bias
        sh = cfg.shift
        p.x = (p.x + m + (i & 7)) & 255
        p.y = (p.y + b + ((i >> 2) & 7)) & 255
        p.z = (p.z + (p.x >> sh)) & 255
        total = (total + p.sum) & 0x3fffffff
    return total
