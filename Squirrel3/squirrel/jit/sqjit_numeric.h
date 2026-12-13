#ifndef SQJIT_NUMERIC_H
#define SQJIT_NUMERIC_H
#include "sqpcheader.h"
#include <vector>
struct SQFunctionProto;
struct SQClosure;
// Positive kinds are SQNativeMathKind, zero is tofloat.
constexpr SQInteger SQ_JIT_TO_INTEGER = -1;
struct SQJitNumericBinding { SQObjectPtr key; SQInteger kind; };
bool sqjit_numbers_match(const std::vector<SQJitNumericBinding> &numbers, SQObjectPtr *stack, SQClosure *closure);
class SQJitNumericPlan {
public:
    bool Build(SQFunctionProto *,SQObjectPtr *,SQClosure *,const std::vector<SQInteger> &);
    SQFunctionProto *Lowered() const;
    std::vector<SQInteger> temporary_writes;
    std::vector<SQJitNumericBinding> bindings;
private:
    SQObjectPtr lowered;
};
#endif
