#ifndef SQJIT_LLVM_COMPARE_H
#define SQJIT_LLVM_COMPARE_H

#include "sqbytecode.h"
#include <llvm-c/Core.h>

// The math library returns the first NaN, and keeps the first argument
// on a tie, including opposite signs of zero.
inline LLVMValueRef sqjit_llvm_extreme(LLVMBuilderRef b, bool minimum,
                                     LLVMValueRef x, LLVMValueRef y)
{
    auto wins = LLVMBuildFCmp(b, minimum ? LLVMRealOLE : LLVMRealOGE, x, y, "first_wins");
    auto nan = LLVMBuildFCmp(b, LLVMRealUNO, x, x, "first_nan");
    return LLVMBuildSelect(b, LLVMBuildOr(b, wins, nan, "keep_first"), x, y, "extreme");
}

// Match math_clamp's lower-bound precedence even for reversed bounds.
inline LLVMValueRef sqjit_llvm_clamp(LLVMBuilderRef b, LLVMValueRef x,
                                    LLVMValueRef lo, LLVMValueRef hi, bool integer)
{
    auto below = integer ? LLVMBuildICmp(b, LLVMIntSLT, x, lo, "below")
                         : LLVMBuildFCmp(b, LLVMRealOLT, x, lo, "below");
    auto above = integer ? LLVMBuildICmp(b, LLVMIntSGT, x, hi, "above")
                         : LLVMBuildFCmp(b, LLVMRealOGT, x, hi, "above");
    auto upper = LLVMBuildSelect(b, above, hi, x, "upper");
    auto result = LLVMBuildSelect(b, below, lo, upper, "bounded");
    if(integer) return result;
    auto nan = LLVMBuildOr(b, LLVMBuildFCmp(b, LLVMRealUNO, x, lo, "unordered_lo"),
                           LLVMBuildFCmp(b, LLVMRealUNO, x, hi, "unordered_hi"), "any_nan");
    auto sum = LLVMBuildFAdd(b, LLVMBuildFAdd(b, x, lo, "add_lo"), hi, "add_hi");
    return LLVMBuildSelect(b, nan, sum, result, "clamp");
}

// SQVM::ObjCmp considers identical float bits equal, including identical
// NaNs. Mixed tags use numeric equality. Otherwise only ordered less-than
// produces -1. The == and != bytecodes use SQVM::IsEqual instead.
inline LLVMValueRef sqjit_llvm_float_order(LLVMBuilderRef b, LLVMTypeRef word,
    SQInteger op, LLVMValueRef lhs, LLVMValueRef rhs, LLVMValueRef both_float)
{
    auto less = LLVMBuildFCmp(b, LLVMRealOLT, lhs, rhs, "ordered_less");
    if(op == CMP_L) return less;
    if(op == CMP_GE) return LLVMBuildNot(b, less, "greater_equal");
    auto same = LLVMBuildICmp(b, LLVMIntEQ, LLVMBuildBitCast(b, lhs, word, "lhs_bits"),
                              LLVMBuildBitCast(b, rhs, word, "rhs_bits"), "same_bits");
    auto numeric = LLVMBuildFCmp(b, LLVMRealOEQ, lhs, rhs, "numeric_equal");
    auto equal = LLVMBuildSelect(b, both_float, same, numeric, "cmp_equal");
    auto le = LLVMBuildOr(b, less, equal, "less_equal");
    return op == CMP_LE ? le : LLVMBuildNot(b, le, "greater");
}

inline LLVMValueRef sqjit_llvm_float_order(LLVMBuilderRef b, LLVMTypeRef word,
    SQInteger op, LLVMValueRef lhs, LLVMValueRef rhs, bool both_float)
{
    auto flag = LLVMConstInt(LLVMInt1TypeInContext(LLVMGetTypeContext(word)), both_float, false);
    return sqjit_llvm_float_order(b, word, op, lhs, rhs, flag);
}

#endif
