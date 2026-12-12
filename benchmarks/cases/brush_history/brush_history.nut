// Old samples must survive subsequent updates and ring wrap.
class BrushSample {
    x = 0.0
    y = 0.0
    pressure = 0.0
    constructor(x, y, p) { this.x = x; this.y = y; this.pressure = p }
    function smooth(x, y, p) {
        return BrushSample(this.x + (x - this.x) * 0.25, this.y + (y - this.y) * 0.25,
                           this.pressure + (p - this.pressure) * 0.5)
    }
}

class BrushStroke {
    last = null
    constructor() { this.last = BrushSample(0.0, 0.0, 0.0) }
    function sampleBrush(x, y, p) {
        local prev = this.last
        this.last = prev.smooth(x, y, p)
        return { start = prev, finish = this.last }
    }
}

function brush_history_kernel(n) {
    local brush = BrushStroke()
    local history = array(8, brush.last)
    local total = 0.0
    for (local i = 0; i < n; ++i) {
        local segment = brush.sampleBrush((i & 63) * 0.25, (i * 7 & 127) * 0.125, (i & 15) * 0.0625)
        local old = history[i & 7]
        history[i & 7] = segment.finish
        total += (segment.finish.x - old.x) * segment.start.pressure + old.y * segment.finish.pressure
    }
    return total
}
