/* Internal lowered IR only: never installed as executable VM bytecode. */
#ifndef SQJIT_NUMERIC_OPS_H
#define SQJIT_NUMERIC_OPS_H
#include "../sqopcodes.h"
#include "../sqnativebuiltins.h"
constexpr SQOpcode SQJIT_OP_TOFLOAT = (SQOpcode)0x80;
constexpr SQOpcode SQJIT_OP_MATH = (SQOpcode)0x81;
constexpr SQOpcode SQJIT_OP_VECTOR_APPEND = (SQOpcode)0x82;
constexpr SQOpcode SQJIT_OP_VECTOR_GET = (SQOpcode)0x83;
constexpr SQOpcode SQJIT_OP_VECTOR_LEN = (SQOpcode)0x84;
constexpr SQOpcode SQJIT_OP_INSTANCE = (SQOpcode)0x85;
constexpr SQOpcode SQJIT_OP_CLASS_GUARD = (SQOpcode)0x86;
constexpr SQOpcode SQJIT_OP_INPUT_LOAD = (SQOpcode)0x87;
constexpr SQOpcode SQJIT_OP_VECTOR_SET = (SQOpcode)0x88;
constexpr SQOpcode SQJIT_OP_VECTOR_ALLOC = (SQOpcode)0x89;
constexpr SQOpcode SQJIT_OP_SELF_CALL = (SQOpcode)0x8A;
constexpr SQOpcode SQJIT_OP_STR_LEN = (SQOpcode)0x8B;
constexpr SQOpcode SQJIT_OP_STR_GET = (SQOpcode)0x8C;
constexpr SQOpcode SQJIT_OP_CLASS_IS = (SQOpcode)0x8D;
constexpr SQOpcode SQJIT_OP_BASE_METHOD = (SQOpcode)0x8E;
#endif
