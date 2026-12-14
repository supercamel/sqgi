/* Guarded expansion of ordinary root-table scalar helper calls. */
#ifndef SQJIT_SCALAR_INLINE_H
#define SQJIT_SCALAR_INLINE_H
#include "sqpcheader.h"
#include "sqjit_value.h"
#include "sqjit_numeric.h"
#include <vector>
struct SQFunctionProto;
struct SQClosure;
SQInteger sqjit_can_defer_caught_error(SQSharedState *ss);
bool sqjit_lower_static_traps(SQFunctionProto *proto, std::vector<SQInteger> &temporary_writes,
    SQObjectPtr &lowered, bool &has_throws);
struct SQJitScalarBinding {
    // Strings and weak references are non-GC objects. Do not retain a closure
    // strongly in an artifact that is not traversed by Squirrel's collector.
    SQObjectPtr key, target;
};
bool sqjit_lower_local_closures(SQFunctionProto *proto, SQObjectPtr *entry, SQClosure *closure,
    std::vector<SQJitScalarBinding> &bindings, std::vector<SQInteger> &temporary_writes, SQObjectPtr &lowered,
    bool indexed_cells = false, bool private_arrays = false);
struct SQJitParamClosureBinding {
    SQInteger param = -1;
    SQObjectPtr proto; // SQFunctionProto (refcounted, non-GC)
    std::vector<SQJitSlotKind> outer_kinds;
    std::vector<SQInteger> outer_types;
};
class SQJitScalarInlinePlan {
public:
    bool Build(SQFunctionProto *proto, SQObjectPtr *entry, SQClosure *closure, bool defer_factories = false);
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
