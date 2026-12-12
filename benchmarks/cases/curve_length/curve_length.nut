// Approximate a cubic Bezier arc with 16 chords using de Casteljau subdivision.
class CurvePoint {
    x = 0.0
    y = 0.0
    constructor(x, y) { this.x = x; this.y = y }
    function toward(b, t) {
        return CurvePoint(this.x + (b.x - this.x) * t, this.y + (b.y - this.y) * t)
    }
    function distance(b) {
        local dx = b.x - this.x, dy = b.y - this.y
        return sqrt(dx * dx + dy * dy)
    }
}

class CubicCurve {
    start = null
    finish = null
    constructor() {
        this.start = CurvePoint(0.0, 0.0)
        this.finish = CurvePoint(8.0, 1.0)
    }
    function point(a, b, t) {
        local u = this.start.toward(a, t)
        local v = a.toward(b, t)
        local w = b.toward(this.finish, t)
        return u.toward(v, t).toward(v.toward(w, t), t)
    }
    function measureArc(x, y) {
        local a = CurvePoint(x, 4.0)
        local b = CurvePoint(6.0, y)
        local prev = this.start
        local length = 0.0
        for (local k = 1; k <= 16; ++k) {
            local next = this.point(a, b, k * 0.0625)
            length += prev.distance(next)
            prev = next
        }
        return length
    }
}

function curve_length_kernel(n) {
    local curve = CubicCurve()
    local total = 0.0
    for (local i = 0; i < n; ++i) {
        total += curve.measureArc((i & 127) * 0.03125, (i * 23 & 255) * 0.03125 - 4.0)
    }
    return total
}
