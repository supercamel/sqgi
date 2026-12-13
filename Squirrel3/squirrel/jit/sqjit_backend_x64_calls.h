/* Shared function/loop lowering for pure, identity-guarded calls. */
#ifndef SQJIT_BACKEND_X64_CALLS_H
#define SQJIT_BACKEND_X64_CALLS_H
#include "sqjit_backend_x64_emit.h"
#include "sqjit_intrinsics.h"
#include "sqbytecode.h"
#include <functional>
#include <vector>
struct SQFunctionProto;
SQSlotSet sqjit_x64_captured_locals(SQFunctionProto *proto);

class SQJitX64Calls {
public:
    typedef std::function<bool(SQInteger)> Ensure;
    SQJitX64Calls(SQFunctionProto *proto, SQObjectPtr *entry, SQJitNativeCodeBuffer &buf, std::vector<SQObjectPtr> &dependencies,
        SQJitSlotState *slots, SQInteger closure_slot, bool loop,
        Ensure ensure_int, Ensure ensure_float, std::function<bool()> guard, SQInteger leaf_scratch_slots,
        SQInteger closure_parameter);
    static SQInteger LeafScratchSlots(SQFunctionProto *proto, SQObjectPtr *entry, const SQBytecodeAnalysis &analysis,
        SQInteger first, SQInteger last, SQInteger &closure_parameter, SQClosure *caller = nullptr);
    bool HoistGuards(const SQBytecodeAnalysis &analysis, SQInteger first, SQInteger last, SQClosure *caller = nullptr);
    bool HasMath() const { return !_hoisted_math.empty(); }
    void SetPrivateSlots(const SQSlotSet &slots) { _private_slots = slots; }
    void Begin(const SQInstruction &inst);
    void RequireStableHeap() { _stable_heap = true; }
    bool Prepare(const SQInstruction &inst, SQInteger first, SQInteger last);
    bool Call(const SQInstruction &inst, bool scalar_temp, SQInteger temp_type);
    bool CopyScalar(SQInteger target, SQInteger source);
private:
    struct Prepared {
        Prepared() : math(NULL), leaf(NULL), conversion(false), string_length(false), receiver(-1) {}
        const SQNativeMathSpec *math;
        SQFunctionProto *leaf;
        bool conversion;
        bool string_length;
        SQInteger receiver;
    };
    enum MathAction { Ordinary, Fold, Pair, Reuse };
    struct MathPlan { const SQNativeMathSpec *spec; MathAction action; };
    std::vector<MathPlan> _math;
    SQSlotSet _private_slots;
    bool PlanMath(SQInteger first, SQInteger last);
    bool EmitMath(const SQInstruction &i, const SQNativeMathSpec &spec);
    struct HoistedMath { SQInteger literal; const SQNativeMathSpec *spec; };
    std::vector<HoistedMath> _hoisted_math;
    struct HoistedLeaf { SQInteger literal; SQWeakRef *prototype; };
    std::vector<HoistedLeaf> _hoisted_leaf;
    SQInteger _leaf_scratch_slots, _inlined_instructions;
    SQInteger _closure_parameter;
    std::vector<SQJitSlotKind> _capture_kinds;
    bool _hoisted_conversion, _hoisted_string_length, _stable_heap;
    Prepared _prepared[MAX_FUNC_STACKSIZE];
    SQFunctionProto *_proto;
    SQObjectPtr *_entry;
    SQJitNativeCodeBuffer &_buf;
    std::vector<SQObjectPtr> &_dependencies;
    SQJitSlotState *_slots;
    SQInteger _closure_slot;
    bool _loop;
    const SQBytecodeAnalysis *_analysis;
    Ensure _ensure_int, _ensure_float;
    std::function<bool()> _guard;
    bool GuardResult();
    bool MathGuard(SQInteger base, SQInteger literal, const SQNativeMathSpec *spec, SQInteger ip);
    bool ConversionGuard(const SQObjectPtr &key);
    bool LeafGuard(SQInteger base, SQInteger literal, SQWeakRef *prototype);
    bool HoistClosureParameter();
    bool InlineLeaf(SQFunctionProto *callee, const SQInstruction &call, bool scalar_temp, SQInteger temp_type,
        const std::vector<SQJitSlotKind> &captures = {});
    bool ConvertInteger(SQInteger from, SQInteger to);
    SQInteger FloatArgument(SQInteger slot, SQInteger scratch);
};
#endif
