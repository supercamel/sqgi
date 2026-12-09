#ifndef _SQJIT_IR_H_
#define _SQJIT_IR_H_

#include "sqjit.h"

// Typed SSA mid-level IR tier for hot object/table/math functions:
//   Bytecode + Feedback -> Typed SSA IR (with interprocedural inlining)
//   -> Guard Elimination & Constant/Type Folding
//   -> Unified Instance & Table Escape Analysis + SROA (with in-place field reuse)
//   -> Compact LLVM IR -> ORC JIT
SQJitCompileResult sqjit_ir_compile(SQFunctionProto *p, SQObjectPtr *entry_stack,
                                    SQClosure *closure, SQJitNative *native);

#endif // _SQJIT_IR_H_
