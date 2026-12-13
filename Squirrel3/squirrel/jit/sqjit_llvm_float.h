/*  see copyright notice in squirrel.h */
#ifndef SQJIT_LLVM_FLOAT_H
#define SQJIT_LLVM_FLOAT_H

#include <llvm-c/Core.h>
#include <cstdint>
#include "llvm_jit.h"

// SQVM::ObjCmp and castf2i observe the sign of a NaN. LLVM folds invalid
// operations on non-NaN constants to a positive quiet NaN. SSE produces
// the negative indefinite value. Preserve NaNs supplied by the program.
inline LLVMValueRef sqjit_llvm_float_binary(LLVMBuilderRef b, LLVMOpcode op,
    LLVMValueRef lhs, LLVMValueRef rhs)
{
    auto result = LLVMBuildBinOp(b, op, lhs, rhs, "fp");
#if defined(__x86_64__) || defined(_M_X64)
    if(LLVMIsAConstantFP(result) && LLVMGetTypeKind(LLVMTypeOf(result)) == LLVMDoubleTypeKind &&
       LLVMIsAConstantFP(lhs) && LLVMIsAConstantFP(rhs)) {
        auto word = LLVMInt64TypeInContext(LLVMGetTypeContext(LLVMTypeOf(result)));
        auto nan = [word](LLVMValueRef v) {
            auto bits = LLVMConstIntGetZExtValue(LLVMConstBitCast(v, word));
            return (bits & UINT64_C(0x7fffffffffffffff)) > UINT64_C(0x7ff0000000000000);
        };
        if(nan(result) && !nan(lhs) && !nan(rhs)) {
            auto bits = LLVMConstInt(word, UINT64_C(0xfff8000000000000), false);
            return LLVMConstBitCast(bits, LLVMTypeOf(result));
        }
    }
#endif
    return result;
}

// Promote bytecode slots before LLVM's normal simplification pipeline.
// Follow bitcasts between slot words and doubles so a constant chain
// receives the same treatment as a binary operation built directly in SSA.
inline LLVMErrorRef sqjit_llvm_fold_float_chains(LLVMModuleRef mod)
{
#if defined(__x86_64__) || defined(_M_X64)
    if(auto err = sqgi_llvm::run_passes(mod, "function(mem2reg)", nullptr)) return err;
    auto b = LLVMCreateBuilderInContext(LLVMGetModuleContext(mod));
    for(auto fn = LLVMGetFirstFunction(mod); fn; fn = LLVMGetNextFunction(fn)) {
        for(auto bb = LLVMGetFirstBasicBlock(fn); bb; bb = LLVMGetNextBasicBlock(bb)) {
            for(auto inst = LLVMGetFirstInstruction(bb); inst; inst = LLVMGetNextInstruction(inst)) {
                auto op = LLVMGetInstructionOpcode(inst);
                LLVMValueRef value = nullptr;
                if(op == LLVMBitCast || op == LLVMSIToFP || op == LLVMFNeg) {
                    auto x = LLVMGetOperand(inst, 0);
                    if(!LLVMIsAConstantInt(x) && !LLVMIsAConstantFP(x)) continue;
                    if(op == LLVMFNeg) value = LLVMBuildFNeg(b, x, "");
                    else value = LLVMBuildCast(b, op, x, LLVMTypeOf(inst), "");
                } else if(op == LLVMFAdd || op == LLVMFSub || op == LLVMFMul || op == LLVMFDiv) {
                    auto x = LLVMGetOperand(inst, 0), y = LLVMGetOperand(inst, 1);
                    if(!LLVMIsAConstantFP(x) || !LLVMIsAConstantFP(y)) continue;
                    value = sqjit_llvm_float_binary(b, op, x, y);
                }
                if(value && LLVMIsConstant(value)) LLVMReplaceAllUsesWith(inst, value);
            }
        }
    }
    LLVMDisposeBuilder(b);
#endif
    return LLVMErrorSuccess;
}
#endif
