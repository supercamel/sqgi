/* Canonical floating registers at loop headers, with ordinary memory exits. */
#ifndef SQJIT_BACKEND_X64_FLOAT_LOOPS_H
#define SQJIT_BACKEND_X64_FLOAT_LOOPS_H
#include "sqjit_backend_x64_emit.h"
#include "sqbytecode.h"
#include <map>

// The hot edge of a conditional keeps the current registers. An exit can
// simply spill. A returning slow path must restore their physical contents.
struct SQJitX64FloatSnapshot {
    explicit SQJitX64FloatSnapshot(const SQJitNativeCodeBuffer &buf);
    bool Restore(SQJitNativeCodeBuffer &buf, bool reload = false) const;
private:
    SQInteger saved[SQJitNativeCodeBuffer::FLOAT_REGISTERS];
    std::vector<SQInteger> aliases[SQJitNativeCodeBuffer::FLOAT_REGISTERS];
};

struct SQFunctionProto;
class SQJitX64FloatLoops {
public:
    SQJitX64FloatLoops(SQFunctionProto *proto, const SQBytecodeAnalysis &analysis,
        SQInteger first, SQInteger last, bool enabled, bool private_iteration = false);
    bool Enter(SQInteger ip, SQJitNativeCodeBuffer &buf, const SQJitSlotState *slots);
    bool Condition(SQInteger ip, SQJitNativeCodeBuffer &buf, SQJitNativeJcc condition, SQInteger *patch);
    bool Jump(SQInteger target, SQJitNativeCodeBuffer &buf, SQInteger *patch);
private:
    struct Header { SQInteger test; std::vector<SQInteger> slots; };
    std::map<SQInteger, Header> _headers;
    // A loop can compute its limit at the top of the header block.
    std::map<SQInteger, SQInteger> _tests; // conditional branch -> block start
    SQFunctionProto *_proto;
    const SQBytecodeAnalysis &_analysis;
};
#endif
