// Reflect a direction twice, first at a perfect surface then a lossy one.
class RayDirection {
    x = 0.0
    y = 0.0
    constructor(x, y) { this.x = x; this.y = y }
    function _sub(b) { return RayDirection(this.x - b.x, this.y - b.y) }
    function _mul(k) { return RayDirection(this.x * k, this.y * k) }
    function dot(b) { return this.x * b.x + this.y * b.y }
    function bounce(normal, restitution = 1.0) {
        return this - normal * ((1.0 + restitution) * this.dot(normal))
    }
    function reflectRay(x, y) {
        local first = this.bounce(RayDirection(x, y))
        local second = first.bounce(RayDirection(-y, x), 0.75)
        return second.dot(this) + first.dot(second) * 0.25
    }
}

function ray_reflect_kernel(n) {
    local total = 0.0
    for (local i = 0; i < n; ++i) {
        local ray = RayDirection(((i * 13 & 255) - 128) * 0.015625, (i & 63) * 0.03125)
        local a = (i * 31 & 127) * 0.0078125
        local scale = 1.0 / sqrt(a * a + 1.0)
        total += ray.reflectRay(a * scale, scale)
    }
    return total
}
