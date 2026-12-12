#ifndef SQJIT_BACKEND_X64_SCALAR_H
#define SQJIT_BACKEND_X64_SCALAR_H
#include "sqjit_object_inline.h"
#include "sqjit_scalar_inline.h"

void sqjit_x64_simplify_object_copies(std::vector<SQInstruction> &code, SQInteger slots);
bool sqjit_x64_numbers_match(const std::vector<SQJitNumericBinding> &numbers, SQObjectPtr *stack, SQClosure *closure);

// Dependencies of a whole function whose allocations and calls were eliminated.
// Only scalar values, strings and weak identities survive compilation.
struct SQJitX64ScalarPlan {
    bool Build(SQFunctionProto *proto, SQObjectPtr *entry, SQClosure *closure,
        SQObjectPtr &lowered, SQInteger &allocations, SQInteger &calls);
    bool Guard(SQObjectPtr *entry, SQClosure *closure) const;
    bool replaces_temporary = false;
    bool catches = false;
    bool retry = false;
private:
    std::vector<SQJitClassBinding> classes;
    std::vector<SQJitScalarBinding> functions;
    std::vector<SQJitNumericBinding> numbers;
    SQObjectPtr array_constructor;
    SQInteger graph_flags = 0;
    unsigned array_stages = 0;
};
#endif
