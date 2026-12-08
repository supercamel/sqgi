/* Guarded expansion of ordinary root-table scalar helper calls. */
#ifndef SQJIT_SCALAR_INLINE_H
#define SQJIT_SCALAR_INLINE_H
#include "sqpcheader.h"
#include "sqjit_value.h"
#include "sqjit_numeric.h"
#include <vector>
struct SQFunctionProto;
struct SQClosure;
struct SQJitScalarBinding {
    // Strings and weak references are non-GC objects. Do not retain a closure
    // strongly in an artifact that is not traversed by Squirrel's collector.
    SQObjectPtr key, target;
};
struct SQJitParamClosureBinding {
    SQInteger param = -1;
    SQObjectPtr proto; // SQFunctionProto (refcounted, non-GC)
    std::vector<SQJitSlotKind> outer_kinds;
    std::vector<SQInteger> outer_types;
};
class SQJitScalarInlinePlan {
public:
    bool Build(SQFunctionProto *proto, SQObjectPtr *entry, SQClosure *closure);
    SQFunctionProto *Lowered() const;
    std::vector<SQJitScalarBinding> bindings;
    std::vector<SQJitNumericBinding> numeric_bindings;
    std::vector<SQInteger> temporary_writes;
    SQJitParamClosureBinding param_closure;
    bool has_self_calls = false;
private:
    SQObjectPtr lowered;
};
#endif
