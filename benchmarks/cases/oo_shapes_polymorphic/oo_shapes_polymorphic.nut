class OoShape {
    function area() { return 0.0 }
    function perimeter() { return 0.0 }
    function scale(f) {}
}

class OoCircle extends OoShape {
    r = 0.0
    constructor(r) { this.r = r }
    function area() { return 3.141592653589793 * this.r * this.r }
    function perimeter() { return 6.283185307179586 * this.r }
    function scale(f) { this.r = this.r * f }
}

class OoRect extends OoShape {
    w = 0.0
    h = 0.0
    constructor(w, h) { this.w = w; this.h = h }
    function area() { return this.w * this.h }
    function perimeter() { return 2.0 * (this.w + this.h) }
    function scale(f) { this.w = this.w * f; this.h = this.h * f }
}

class OoTriangle extends OoShape {
    b = 0.0
    h = 0.0
    side = 0.0
    constructor(b, h, side) { this.b = b; this.h = h; this.side = side }
    function area() { return 0.5 * this.b * this.h }
    function perimeter() { return this.b + 2.0 * this.side }
    function scale(f) { this.b = this.b * f; this.h = this.h * f; this.side = this.side * f }
}

class OoCapsule extends OoShape {
    r = 0.0
    len = 0.0
    constructor(r, len) { this.r = r; this.len = len }
    function area() { return 3.141592653589793 * this.r * this.r + 2.0 * this.r * this.len }
    function perimeter() { return 6.283185307179586 * this.r + 2.0 * this.len }
    function scale(f) { this.r = this.r * f; this.len = this.len * f }
}

function oo_shapes_polymorphic_kernel(n) {
    local shapes = [
        OoCircle(1.5),
        OoRect(2.0, 3.5),
        OoTriangle(4.0, 2.5, 3.0),
        OoCapsule(1.0, 4.0),
        OoCircle(2.25),
        OoRect(1.5, 2.0),
        OoTriangle(3.0, 2.0, 2.5),
        OoCapsule(0.75, 3.0)
    ]
    local total = 0.0
    for (local i = 0; i < n; i++) {
        local offset = (i & 1) * 4
        for (local k = 0; k < 4; k++) {
            local s = shapes[offset + k]
            total = total + s.area() * 0.001 + s.perimeter() * 0.0005
        }
        local target = shapes[i & 7]
        target.scale((i & 8) == 0 ? 2.0 : 0.5)
    }
    return total
}
