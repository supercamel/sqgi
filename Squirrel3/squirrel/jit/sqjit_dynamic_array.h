#ifndef SQJIT_DYNAMIC_ARRAY_H
#define SQJIT_DYNAMIC_ARRAY_H
#include "sqpcheader.h"
#include <vector>
struct SQFunctionProto;
struct SQClosure;
class SQJitDynamicArrayPlan {
public:
    bool Build(SQFunctionProto *,const std::vector<SQInteger> &,SQObjectPtr *entry=nullptr,SQClosure *closure=nullptr);
    SQFunctionProto *Lowered() const;
    std::vector<SQInteger> temporary_writes;
    SQObjectPtr array_ctor_key;
private:
    SQObjectPtr lowered;
};
#endif
