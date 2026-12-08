class OoProtoState {
  handle(ctx, b) { return 0; }
}

class OoIdleState extends OoProtoState {
  handle(ctx, b) {
    if (b === 0x55) {
      ctx.acc = 0;
      ctx.set_state(ctx.s_header);
      return 1;
    }
    return 0;
  }
}

class OoHeaderState extends OoProtoState {
  handle(ctx, b) {
    const len = (b & 7) + 1;
    ctx.rem = len;
    ctx.acc = (ctx.acc + b * 3) & 0x3fffffff;
    ctx.set_state(ctx.s_payload);
    return 2;
  }
}

class OoPayloadState extends OoProtoState {
  handle(ctx, b) {
    ctx.acc = (ctx.acc * 5 + b) & 0x3fffffff;
    ctx.rem = ctx.rem - 1;
    if (ctx.rem <= 0) {
      ctx.set_state(ctx.s_checksum);
    }
    return 3;
  }
}

class OoChecksumState extends OoProtoState {
  handle(ctx, b) {
    ctx.frames = ctx.frames + 1;
    const res = (ctx.acc ^ b) & 0x3fffffff;
    ctx.set_state(ctx.s_idle);
    return res;
  }
}

class OoProtoContext {
  constructor() {
    this.s_idle = new OoIdleState();
    this.s_header = new OoHeaderState();
    this.s_payload = new OoPayloadState();
    this.s_checksum = new OoChecksumState();
    this.state = this.s_idle;
    this.acc = 0;
    this.rem = 0;
    this.frames = 0;
  }
  set_state(st) {
    this.state = st;
  }
  feed(b) {
    return this.state.handle(this, b);
  }
}

function oo_state_machine_kernel(n) {
  const stream = [
    0x00, 0x55, 0x03, 10, 20, 30, 40, 0x7a,
    0x55, 0x01, 99, 77, 0x3c, 0x11, 0x55, 0x02,
  ];
  const ctx = new OoProtoContext();
  let total = 0;
  for (let i = 0; i < n; i++) {
    let b = stream[i & 15];
    if ((i & 31) === 15) b = 0x55;
    total = (total + ctx.feed(b)) & 0x3fffffff;
  }
  return (total + ctx.frames * 13) & 0x3fffffff;
}
