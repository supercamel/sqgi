// A regulator changes position in fixed steps and tracks its signed error.
class Regulator {
    position = 0.0
    function adjust(target) {
        local step = target > this.position ? 0.375 : -0.25
        this.position = this.position + step
        return target - this.position
    }
}
function regulate(controller, n) {
    local total = 0.0
    for (local i = 0; i < n; ++i) {
        local target = (((i * 47) ^ (i >> 4)) & 255) * 0.125
        total += controller.adjust(target)
    }
    return total
}
function pressure_control_kernel(n) {
    local controller = Regulator()
    return regulate(controller, n) + controller.position * 3.0
}
