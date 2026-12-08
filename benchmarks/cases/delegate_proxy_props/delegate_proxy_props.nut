class OoVirtualProps {
    _data = null
    constructor(a, b, c) {
        this._data = [a, b, c]
    }
    function _get(k) {
        if (k == "x") return this._data[0]
        if (k == "y") return this._data[1]
        if (k == "z") return this._data[2]
        if (k == "sum") return this._data[0] + this._data[1] + this._data[2]
        throw null
    }
    function _set(k, v) {
        if (k == "x") { this._data[0] = v; return v }
        if (k == "y") { this._data[1] = v; return v }
        if (k == "z") { this._data[2] = v; return v }
        throw null
    }
}

function delegate_proxy_props_kernel(n) {
    local base_cfg = { mult = 3, bias = 7 }
    local cfg = { shift = 2 }
    cfg.setdelegate(base_cfg)
    local p = OoVirtualProps(1, 2, 3)
    local total = 0
    for (local i = 0; i < n; i++) {
        local m = cfg.mult
        local b = cfg.bias
        local sh = cfg.shift
        p.x = (p.x + m + (i & 7)) & 255
        p.y = (p.y + b + ((i >> 2) & 7)) & 255
        p.z = (p.z + (p.x >> sh)) & 255
        total = (total + p.sum) & 0x3fffffff
    }
    return total
}
