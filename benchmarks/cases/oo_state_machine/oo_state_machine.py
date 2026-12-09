class OoProtoState:
    def handle(self, ctx, b):
        return 0


class OoIdleState(OoProtoState):
    def handle(self, ctx, b):
        if b == 0x55:
            ctx.acc = 0
            ctx.set_state(ctx.s_header)
            return 1
        return 0


class OoHeaderState(OoProtoState):
    def handle(self, ctx, b):
        length = (b & 7) + 1
        ctx.rem = length
        ctx.acc = (ctx.acc + b * 3) & 0x3fffffff
        ctx.set_state(ctx.s_payload)
        return 2


class OoPayloadState(OoProtoState):
    def handle(self, ctx, b):
        ctx.acc = (ctx.acc * 5 + b) & 0x3fffffff
        ctx.rem = ctx.rem - 1
        if ctx.rem <= 0:
            ctx.set_state(ctx.s_checksum)
        return 3


class OoChecksumState(OoProtoState):
    def handle(self, ctx, b):
        ctx.frames = ctx.frames + 1
        res = (ctx.acc ^ b) & 0x3fffffff
        ctx.set_state(ctx.s_idle)
        return res


class OoProtoContext:
    def __init__(self):
        self.s_idle = OoIdleState()
        self.s_header = OoHeaderState()
        self.s_payload = OoPayloadState()
        self.s_checksum = OoChecksumState()
        self.state = self.s_idle
        self.acc = 0
        self.rem = 0
        self.frames = 0

    def set_state(self, st):
        self.state = st

    def feed(self, b):
        return self.state.handle(self, b)


def oo_state_machine_kernel(n):
    stream = [
        0x00, 0x55, 0x03, 10, 20, 30, 40, 0x7a,
        0x55, 0x01, 99, 77, 0x3c, 0x11, 0x55, 0x02,
    ]
    ctx = OoProtoContext()
    total = 0
    for i in range(n):
        b = stream[i & 15]
        if (i & 31) == 15:
            b = 0x55
        total = (total + ctx.feed(b)) & 0x3fffffff
    return (total + ctx.frames * 13) & 0x3fffffff
