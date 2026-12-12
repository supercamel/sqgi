/* Unified general-purpose speculative LLVM JIT tier with feedback, unboxing, and precise deopt. */
#ifndef SQJIT_LLVM_GENERAL_H
#define SQJIT_LLVM_GENERAL_H

#include "sqjit_backend.h"

struct SQFunctionProto;
struct SQClosure;
struct SQObjectPtr;
struct SQJitNative;

bool sqjit_llvm_may_suspend(const SQFunctionProto *p);

SQJitCompileResult sqjit_llvm_general_compile(SQFunctionProto *p, SQObjectPtr *entry_stack,
                                              SQClosure *closure, SQJitNative *native);

#endif // SQJIT_LLVM_GENERAL_H
