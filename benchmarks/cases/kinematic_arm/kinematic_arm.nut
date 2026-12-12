// Compose four planar transforms. An interchangeable wrist retains its angle off the arm.
class ArmPose {
    x = 0.0
    y = 0.0
    c = 1.0
    s = 0.0
    constructor(x, y, c, s) { this.x = x; this.y = y; this.c = c; this.s = s }
    function extend(angle, length) {
        local u = cos(angle), v = sin(angle)
        local c = this.c * u - this.s * v, s = this.s * u + this.c * v
        return ArmPose(this.x + length * c, this.y + length * s, c, s)
    }
    function error2(x, y) {
        local dx = this.x - x, dy = this.y - y
        return dx * dx + dy * dy
    }
}

class ArmJoint {
    length = 0.0
    rate = 0.0
    angle = 0.0
    constructor(length, rate) { this.length = length; this.rate = rate }
    function turn(parent, goal) {
        this.angle += (goal - this.angle) * this.rate
        return parent.extend(this.angle, this.length)
    }
}

class PlanarArm {
    origin = null
    shoulder = null
    elbow = null
    wrist = null
    tool = null
    constructor() {
        this.origin = ArmPose(0.0, 0.0, 1.0, 0.0)
        this.shoulder = ArmJoint(2.0, 0.125)
        this.elbow = ArmJoint(1.5, 0.25)
        this.tool = ArmJoint(0.25, 0.5)
    }
    function stepPose(x, y) {
        local a = this.shoulder.turn(this.origin, x)
        local b = this.elbow.turn(a, y - this.shoulder.angle)
        local c = this.wrist.turn(b, x * y)
        local tip = this.tool.turn(c, -this.wrist.angle)
        return tip.error2(3.0 + x, y) + b.error2(2.0, y) * 0.25
    }
}

function kinematic_arm_kernel(n) {
    local arm = PlanarArm(), normal = ArmJoint(1.0, 0.25), spare = ArmJoint(0.75, 0.5)
    local total = 0.0
    for (local i = 0; i < n; ++i) {
        if ((i & 127) == 0) arm.wrist = (i & 128) ? spare : normal
        total += arm.stepPose(((i * 7 & 255) - 128) / 128.0, ((i * 11 & 127) - 64) / 64.0)
    }
    return total
}
