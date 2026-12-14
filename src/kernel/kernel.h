#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace sqkernel {
constexpr size_t MaxParameters = 32;
// ByteBuffer is a read-only pointer to packed bytes, distinct from cell pointers.
enum class Type { Void, I64, F64, Bool, Pointer, ByteBuffer };
struct Field { std::string name; Type type; };
struct Record { std::string name; std::vector<Field> fields; bool is_class = false; };
struct Parameter {
    std::string name, record;
    Type type = Type::Void;
    size_t extent = 0; // positive: borrowed fixed array or one class instance
    bool dynamic = false;
    bool instance = false;
    int length_slot = -1; // hidden ABI argument for runtime-sized arrays
    bool borrowed() const { return extent != 0 || dynamic || instance; }
    Type slot_type() const { return borrowed() && type!=Type::ByteBuffer ? Type::Pointer : type; }
    bool writable = false;
    size_t stride = 1; // 8-byte cells; prototype records contain i64/f64 only
};
enum class Op { Constant, Copy, Add, Sub, Mul, Div, Rem, Math, Neg, Eq, Ne, Lt, Le, Gt, Ge,
                Call, LocalZero, LocalAddress, ElementAddress, Load, Store, Bounds, Require, Jump, JumpFalse, Tick, Return,
                LoadByte };
struct Instruction {
    Op op;
    Type type;
    int dst, a, b;
    uint64_t immediate;
    int line;
    int function;
};
struct CallSite { size_t function; std::vector<int> arguments; };
struct LocalStorage { int first; size_t cells; };
struct Function {
    std::string name;
    Type result = Type::Void;
    std::vector<Parameter> parameters;
    std::vector<Instruction> code;
    std::vector<LocalStorage> local_storage;
    std::vector<CallSite> calls;
    std::vector<Type> slot_types;
    bool floating = false;
    bool checked = false;
    int slots = 0;
    bool exported = false;
    bool is_async = false;
    bool needs_cancel = false;
    std::string owner; // class name for an instance method
    size_t argument_slots() const {
        size_t n = parameters.size();
        for (const auto &p : parameters) if (p.dynamic) ++n;
        return n;
    }
};
struct Call {
    const uint64_t *arguments;
    uint64_t result;
    uint64_t fuel;
    uint32_t error_line;
    uint32_t error_function;
    const volatile uint64_t *cancel;
};
enum Status { Success, BoundsError, RequirementError, BudgetError, ArithmeticError, CancelledError };
class Executable;
struct CompilationStats {
    size_t instructions=0, values=0, local_bytes=0;
    size_t llvm_instructions=0, object_bytes=0;
    double compile_ms=0;
};
struct Module {
    std::string filename;
    std::vector<std::string> filenames;
    std::vector<Record> records;
    std::vector<Function> functions;
    std::vector<std::shared_ptr<Executable>> native;
    CompilationStats stats;
};
using ImportResolver = std::function<bool(const std::string &importer, const std::string &path,
                                          std::string &resolved_path, std::string &source_out,
                                          std::string &error_out)>;
bool supported();
const char *backend_name();
std::shared_ptr<Module> compile(const std::string &source, const std::string &filename, ImportResolver resolver = nullptr);
// Prepared entries borrow executable storage: retain the Module while using one.
struct PreparedCall { int (*entry)(Call *); bool floating; };
PreparedCall prepare(const Module &, size_t function);
// Keep these frequently executed adapters on 64-byte boundaries. Compiler
// growth must not arbitrarily move their FP-control sequence across fetch lines.
#if defined(__GNUC__) || defined(__clang__)
__attribute__((aligned(64)))
#endif
Status execute(PreparedCall, Call &);
#if defined(__GNUC__) || defined(__clang__)
__attribute__((aligned(64)))
#endif
Status execute(const Module &, size_t function, Call &);
bool uses_floating_environment(const Function &);
// Test oracle only; never used as automatic native fallback.
Status interpret(const Module &, size_t function, Call &);
// Backend adapter; never changes the canonical module IR.
Function flatten(const Module &, size_t function, size_t max_slots=384, const std::vector<bool> *inline_sites=nullptr);
void lower(Module &);
void verify(const Module &);
const char *status_name(Status);
}
