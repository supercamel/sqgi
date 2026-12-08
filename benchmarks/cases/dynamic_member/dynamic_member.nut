class PayloadBox {
    payload = null
    label = ""

    constructor(payload, label) {
        this.payload = payload
        this.label = label
    }

    function swap_with(other, label) {
        local previous = this.payload
        this.payload = other.payload
        this.label = label
        other.payload = previous
        return this.payload[0] + other.payload[1]
    }
}

function dynamic_member_kernel(n) {
    local keys = ["x", "y", "z"]
    local state = {
        x = 3,
        y = 5,
        z = 7,
        active = null,
        label = "init"
    }
    local boxes = [
        PayloadBox([1, 2, 3], "a"),
        PayloadBox([4, 5, 6], "b")
    ]
    local sum = 0

    for (local i = 0; i < n; i++) {
        local key = keys[i % 3]
        local old = state[key]
        state[key] = old + (i % 17)
        state.active = boxes[i % 2]
        state.label = key

        local box = state.active
        sum = (sum + box.swap_with(boxes[(i + 1) % 2], key)) % 1000003
        box.payload[i % 3] = (box.payload[i % 3] + state[key] + i) % 997
        sum = (sum + box.payload[(i + 2) % 3] + state[key]) % 1000003
    }

    return sum + state.x * 3 + state.y * 5 + state.z * 7 +
        boxes[0].payload[0] * 11 + boxes[1].payload[2] * 13
}
