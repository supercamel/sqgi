class Vec3 {
    values = null

    constructor(x = 0.0, y = 0.0, z = 0.0) {
        this.values = [x, y, z]
    }

    function get(i) {
        return this.values[i]
    }

    function set(i, v) {
        this.values[i] = v
        return v
    }

    function _add(o) {
        return Vec3(this.values[0] + o.values[0],
                    this.values[1] + o.values[1],
                    this.values[2] + o.values[2])
    }

    function _sub(o) {
        return Vec3(this.values[0] - o.values[0],
                    this.values[1] - o.values[1],
                    this.values[2] - o.values[2])
    }

    function _mul(s) {
        return Vec3(this.values[0] * s,
                    this.values[1] * s,
                    this.values[2] * s)
    }

    function dot(o) {
        return this.values[0] * o.values[0] +
               this.values[1] * o.values[1] +
               this.values[2] * o.values[2]
    }

    function cross(o) {
        return Vec3(this.values[1] * o.values[2] - this.values[2] * o.values[1],
                    this.values[2] * o.values[0] - this.values[0] * o.values[2],
                    this.values[0] * o.values[1] - this.values[1] * o.values[0])
    }
}

function vector_kernel(n) {
    local pos = Vec3(1.0, -2.0, 0.5)
    local vel = Vec3(0.125, -0.250, 0.375)
    local axis = Vec3(0.25, 0.5, -0.75)
    local checksum = 0.0

    for (local i = 0; i < n; i++) {
        local wind = Vec3(((i % 11).tofloat() - 5.0) * 0.01,
                          ((i % 7).tofloat() - 3.0) * 0.02,
                          ((i % 5).tofloat() - 2.0) * 0.015)
        local force = vel.cross(axis) + wind - pos * 0.0125
        pos = pos + force * 0.05
        vel = vel + pos.cross(force) * 0.0025

        local idx = i % 3
        local next = (idx + 1) % 3
        pos.set(next, pos.get(next) * 0.75 + pos.get(idx) * 0.125)
        checksum = checksum + pos.dot(vel) * 0.0001
    }

    return pos.dot(vel) + checksum
}
