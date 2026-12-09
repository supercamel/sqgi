class OoProtoState {
    function handle(ctx, b) { return 0 }
}

class OoIdleState extends OoProtoState {
    function handle(ctx, b) {
        if (b == 0x55) {
            ctx.acc = 0
            ctx.set_state(ctx.s_header)
            return 1
        }
        return 0
    }
}

class OoHeaderState extends OoProtoState {
    function handle(ctx, b) {
        local len = (b & 7) + 1
        ctx.rem = len
        ctx.acc = (ctx.acc + b * 3) & 0x3fffffff
        ctx.set_state(ctx.s_payload)
        return 2
    }
}

class OoPayloadState extends OoProtoState {
    function handle(ctx, b) {
        ctx.acc = (ctx.acc * 5 + b) & 0x3fffffff
        ctx.rem = ctx.rem - 1
        if (ctx.rem <= 0) {
            ctx.set_state(ctx.s_checksum)
        }
        return 3
    }
}

class OoChecksumState extends OoProtoState {
    function handle(ctx, b) {
        ctx.frames = ctx.frames + 1
        local res = (ctx.acc ^ b) & 0x3fffffff
        ctx.set_state(ctx.s_idle)
        return res
    }
}

class OoProtoContext {
    s_idle = null
    s_header = null
    s_payload = null
    s_checksum = null
    state = null
    acc = 0
    rem = 0
    frames = 0
    constructor() {
        this.s_idle = OoIdleState()
        this.s_header = OoHeaderState()
        this.s_payload = OoPayloadState()
        this.s_checksum = OoChecksumState()
        this.state = this.s_idle
        this.acc = 0
        this.rem = 0
        this.frames = 0
    }
    function set_state(st) {
        this.state = st
    }
    function feed(b) {
        return this.state.handle(this, b)
    }
}

function oo_state_machine_kernel(n) {
    local stream = [
        0x00, 0x55, 0x03, 10, 20, 30, 40, 0x7a,
        0x55, 0x01, 99, 77, 0x3c, 0x11, 0x55, 0x02
    ]
    local ctx = OoProtoContext()
    local total = 0
    for (local i = 0; i < n; i++) {
        local b = stream[i & 15]
        if ((i & 31) == 15) b = 0x55
        total = (total + ctx.feed(b)) & 0x3fffffff
    }
    return (total + ctx.frames * 13) & 0x3fffffff
}
