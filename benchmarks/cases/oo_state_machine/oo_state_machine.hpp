#pragma once
#include <memory>

namespace oo_state_ns {
class ProtoContext;

struct ProtoState {
    virtual ~ProtoState() = default;
    virtual Int handle(ProtoContext &ctx, Int b) = 0;
};

struct IdleState final : ProtoState {
    Int handle(ProtoContext &ctx, Int b) override;
};
struct HeaderState final : ProtoState {
    Int handle(ProtoContext &ctx, Int b) override;
};
struct PayloadState final : ProtoState {
    Int handle(ProtoContext &ctx, Int b) override;
};
struct ChecksumState final : ProtoState {
    Int handle(ProtoContext &ctx, Int b) override;
};

class ProtoContext {
public:
    IdleState s_idle;
    HeaderState s_header;
    PayloadState s_payload;
    ChecksumState s_checksum;
    ProtoState *state;
    Int acc = 0;
    Int rem = 0;
    Int frames = 0;
    ProtoContext() : state(&s_idle) {}
    void set_state(ProtoState *st) { state = st; }
    Int feed(Int b) { return state->handle(*this, b); }
};

inline Int IdleState::handle(ProtoContext &ctx, Int b) {
    if (b == 0x55) {
        ctx.acc = 0;
        ctx.set_state(&ctx.s_header);
        return 1;
    }
    return 0;
}

inline Int HeaderState::handle(ProtoContext &ctx, Int b) {
    Int len = (b & 7) + 1;
    ctx.rem = len;
    ctx.acc = (ctx.acc + b * 3) & 0x3fffffff;
    ctx.set_state(&ctx.s_payload);
    return 2;
}

inline Int PayloadState::handle(ProtoContext &ctx, Int b) {
    ctx.acc = (ctx.acc * 5 + b) & 0x3fffffff;
    ctx.rem = ctx.rem - 1;
    if (ctx.rem <= 0) {
        ctx.set_state(&ctx.s_checksum);
    }
    return 3;
}

inline Int ChecksumState::handle(ProtoContext &ctx, Int b) {
    ctx.frames = ctx.frames + 1;
    Int res = (ctx.acc ^ b) & 0x3fffffff;
    ctx.set_state(&ctx.s_idle);
    return res;
}
} // namespace oo_state_ns

BENCH_NOINLINE Int oo_state_machine(Int n) {
    static const Int stream[16] = {
        0x00, 0x55, 0x03, 10, 20, 30, 40, 0x7a,
        0x55, 0x01, 99, 77, 0x3c, 0x11, 0x55, 0x02
    };
    oo_state_ns::ProtoContext ctx;
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        Int b = stream[i & 15];
        if ((i & 31) == 15) b = 0x55;
        total = (total + ctx.feed(b)) & 0x3fffffff;
    }
    return (total + ctx.frames * 13) & 0x3fffffff;
}
