#pragma once

BENCH_NOINLINE Int relay_chain(Int n) {
    struct Relay {
        Int state;
        explicit Relay(Int initial) : state(initial) {}
        virtual Int send(Int x) = 0;
    };
    struct AddRelay : Relay {
        AddRelay() : Relay(11) {}
        Int send(Int x) override { return state = (state + x + 17) & 4095; }
    } a;
    struct FoldRelay : Relay {
        FoldRelay() : Relay(5) {}
        Int send(Int x) override { return state = ((state * 13) ^ x) & 4095; }
    } b;
    struct Chain {
        Relay &first, &second;
        Int forward(Int x) { return second.send(first.send(x)); }
    } paths[] = {{a, b}, {b, a}, {a, a}, {b, b}};
    Int sum = 0;
    for (Int i = 0; i < n; ++i) {
        auto &path = paths[((i * 7) ^ (i >> 4)) & 3];
        sum += path.forward((i * 19 + 3) & 1023);
    }
    return sum + a.state * 7 + b.state * 11;
}
