#ifndef SQGI_LLVM_JIT_H
#define SQGI_LLVM_JIT_H

#include <llvm-c/Core.h>
#include <llvm-c/LLJIT.h>
#include <llvm-c/TargetMachine.h>
#include <llvm-c/Transforms/PassBuilder.h>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

namespace sqgi_llvm {
struct ModuleBuilder {
    explicit ModuleBuilder(const char *name) : module(LLVMModuleCreateWithNameInContext(name, c)) {}
    ModuleBuilder(const ModuleBuilder &) = delete;
    ModuleBuilder &operator=(const ModuleBuilder &) = delete;
    LLVMOrcThreadSafeContextRef thread = LLVMOrcCreateNewThreadSafeContext();
    LLVMContextRef c = LLVMOrcThreadSafeContextGetContext(thread);
    LLVMModuleRef module;
    LLVMBuilderRef b = LLVMCreateBuilderInContext(c);
    LLVMBuilderRef alloca_b = LLVMCreateBuilderInContext(c);
    LLVMOrcThreadSafeModuleRef take_module() {
        auto tsm = LLVMOrcCreateNewThreadSafeModule(module, thread);
        module = nullptr;
        return tsm;
    }
    ~ModuleBuilder() {
        LLVMDisposeBuilder(alloca_b);
        LLVMDisposeBuilder(b);
        if(module) LLVMDisposeModule(module);
        LLVMOrcDisposeThreadSafeContext(thread);
    }
};

namespace detail {
inline void runtime_sincos(double value, double *sine, double *cosine) {
    *sine = std::sin(value);
    *cosine = std::cos(value);
}

#if defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64))
// These are compiler entry points with the probe size in RAX, not ordinary
// C-callable functions. Bind their addresses directly: a C++ forwarding
// function would change the stack frame and violate the probe ABI.
#if defined(__MINGW32__)
extern "C" void ___chkstk_ms();
#else
extern "C" void __chkstk();
#endif
#endif

inline LLVMErrorRef bind_runtime_symbols(LLVMOrcLLJITRef jit) {
    LLVMOrcCSymbolMapPair symbols[3]{};
    size_t count = 0;
    auto add = [&](const char *name, uintptr_t address) {
        auto &symbol = symbols[count++];
        symbol.Name = LLVMOrcLLJITMangleAndIntern(jit, name);
        symbol.Sym.Address = address;
        symbol.Sym.Flags.GenericFlags = LLVMJITSymbolGenericFlagsExported | LLVMJITSymbolGenericFlagsCallable;
    };
    // LLVM can combine sin/cos into this helper even though the input IR only
    // names the separate intrinsics. Keep runtime bindings explicit and small.
    add("sincos", reinterpret_cast<uintptr_t>(&runtime_sincos));
#if defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64))
#if defined(__MINGW32__)
    auto stack_probe = reinterpret_cast<uintptr_t>(&___chkstk_ms);
#else
    auto stack_probe = reinterpret_cast<uintptr_t>(&__chkstk);
#endif
    // Both Win64 spellings have the same probe-only ABI. A statically linked
    // compiler helper need not be exported by the executable or any DLL.
    add("__chkstk", stack_probe);
    add("___chkstk_ms", stack_probe);
#endif
    auto definitions = LLVMOrcAbsoluteSymbols(symbols, count);
    auto error = LLVMOrcJITDylibDefine(LLVMOrcLLJITGetMainJITDylib(jit), definitions);
    if(error) LLVMOrcDisposeMaterializationUnit(definitions);
    return error;
}
} // namespace detail
} // namespace sqgi_llvm

#if defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64))
#include <llvm-c/Core.h>
#include <llvm-c/OrcEE.h>
#include <windows.h>
#include <new>
#include <vector>

namespace sqgi_llvm {
namespace detail {

// LLVM 18's default SectionMemoryManager allocates code and data separately.
// COFF RuntimeDyld caches the lowest section address as ImageBase while loading
// relocations: later sections below that address, or more than 4 GiB away,
// cause a fatal IMAGE_REL_AMD64_ADDR32NB error. Allocate every section of an
// object in increasing order inside one reservation, including unwind data.
class ObjectMemory {
    // Only virtual address space is reserved. Physical pages are committed on
    // demand. This allows ample space for stubs/alignment beyond the kernel's
    // 16 MiB object budget and the bounded bytecode plans, while keeping every
    // intra-object displacement within signed 32-bit range as well.
    static const uintptr_t capacity = 256 * 1024 * 1024;
    struct Section { void *address; SIZE_T size; DWORD protection; };
    unsigned char *base;
    uintptr_t used = 0;
    uintptr_t page_size;
    std::vector<Section> sections;

public:
    ObjectMemory() {
        SYSTEM_INFO info;
        GetSystemInfo(&info);
        page_size = info.dwPageSize;
        base = static_cast<unsigned char *>(VirtualAlloc(
            nullptr, capacity, MEM_RESERVE, PAGE_NOACCESS));
    }
    ~ObjectMemory() { if(base) VirtualFree(base, 0, MEM_RELEASE); }

    uint8_t *allocate(uintptr_t size, unsigned alignment, DWORD protection) noexcept {
        if(!base) return nullptr;
        uintptr_t align = alignment > page_size ? alignment : page_size;
        if((align & (align - 1)) || size > capacity) return nullptr;
        uintptr_t address = (reinterpret_cast<uintptr_t>(base) + used + align - 1) & ~(align - 1);
        uintptr_t offset = address - reinterpret_cast<uintptr_t>(base);
        uintptr_t bytes = ((size ? size : 1) + page_size - 1) & ~(page_size - 1);
        if(offset > capacity || bytes > capacity - offset) return nullptr;
        // Never let a C++ exception cross LLVM's C callbacks (the Windows LLVM
        // DLL may use a different C++ runtime from the SQGI executable).
        try { sections.push_back({reinterpret_cast<void *>(address), bytes, protection}); }
        catch(...) { return nullptr; }
        auto result = static_cast<uint8_t *>(VirtualAlloc(
            reinterpret_cast<void *>(address), bytes, MEM_COMMIT, PAGE_READWRITE));
        if(!result) { sections.pop_back(); return nullptr; }
        used = offset + bytes;
        return result;
    }

    LLVMBool finalize(char **error) {
        for(const auto &section : sections) {
            DWORD previous;
            if(!VirtualProtect(section.address, section.size, section.protection, &previous) ||
               (section.protection == PAGE_EXECUTE_READ &&
                !FlushInstructionCache(GetCurrentProcess(), section.address, section.size))) {
                // LLVM frees this message using its own C runtime.
                if(error) *error = LLVMCreateMessage("Unable to finalize Windows LLVM section memory");
                return 1;
            }
        }
        return 0;
    }
};

inline LLVMOrcObjectLayerRef object_layer(void *, LLVMOrcExecutionSessionRef session, const char *) {
    return LLVMOrcCreateRTDyldObjectLinkingLayerWithMCJITMemoryManagerLikeCallbacks(
        session, nullptr,
        [](void *) -> void * { return new(std::nothrow) ObjectMemory; },
        [](void *) {},
        [](void *context, uintptr_t size, unsigned alignment, unsigned, const char *) -> uint8_t * {
            return context ? static_cast<ObjectMemory *>(context)->allocate(size, alignment, PAGE_EXECUTE_READ) : nullptr;
        },
        [](void *context, uintptr_t size, unsigned alignment, unsigned, const char *, LLVMBool read_only) -> uint8_t * {
            return context ? static_cast<ObjectMemory *>(context)->allocate(size, alignment, read_only ? PAGE_READONLY : PAGE_READWRITE) : nullptr;
        },
        [](void *context, char **error) -> LLVMBool {
            return context ? static_cast<ObjectMemory *>(context)->finalize(error) : 1;
        },
        [](void *context) { delete static_cast<ObjectMemory *>(context); });
}
} // namespace detail
} // namespace sqgi_llvm
#endif

namespace sqgi_llvm {
inline LLVMErrorRef create_jit(LLVMOrcLLJITRef *jit, LLVMCodeGenOptLevel opt_level = LLVMCodeGenLevelDefault) {
    // Target registration is shared by all bytecode tiers and typed kernels.
    static const bool available = [] {
        unsigned major, minor, patch;
        LLVMGetVersion(&major, &minor, &patch);
        return major == 18 && !LLVMInitializeNativeTarget() && !LLVMInitializeNativeAsmPrinter();
    }();
    if(!available) return LLVMCreateStringError("LLVM 18 native target unavailable");
#if defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64))
    auto builder = LLVMOrcCreateLLJITBuilder();
#if defined(__MINGW32__)
    // Match SQGI's runtime ABI, including compiler helper names, even when
    // the LLVM C DLL itself was built with MSVC.
    LLVMOrcJITTargetMachineBuilderRef target = nullptr;
    if(auto error = LLVMOrcJITTargetMachineBuilderDetectHost(&target)) {
        LLVMOrcDisposeLLJITBuilder(builder);
        return error;
    }
    LLVMOrcJITTargetMachineBuilderSetTargetTriple(target, "x86_64-w64-windows-gnu");
    LLVMOrcLLJITBuilderSetJITTargetMachineBuilder(builder, target);
#endif
    LLVMOrcLLJITBuilderSetObjectLinkingLayerCreator(builder, detail::object_layer, nullptr);
    // LLVM takes ownership of the builder even if creation fails.
    auto error = LLVMOrcCreateLLJIT(jit, builder);
#else
    LLVMOrcLLJITBuilderRef builder = nullptr;
    if(opt_level != LLVMCodeGenLevelDefault) {
        char *triple = LLVMGetDefaultTargetTriple();
        LLVMTargetRef target = nullptr;
        char *message = nullptr;
        if(triple && !LLVMGetTargetFromTriple(triple, &target, &message)) {
            char *cpu = LLVMGetHostCPUName();
            char *features = LLVMGetHostCPUFeatures();
            LLVMTargetMachineRef tm = LLVMCreateTargetMachine(
                target, triple, cpu, features,
                opt_level, LLVMRelocDefault, LLVMCodeModelJITDefault);
            LLVMDisposeMessage(cpu);
            LLVMDisposeMessage(features);
            if(tm) {
                builder = LLVMOrcCreateLLJITBuilder();
                auto jtmb = LLVMOrcJITTargetMachineBuilderCreateFromTargetMachine(tm);
                LLVMOrcLLJITBuilderSetJITTargetMachineBuilder(builder, jtmb);
            }
        } else if(message) {
            LLVMDisposeMessage(message);
        }
        if(triple) LLVMDisposeMessage(triple);
    }
    auto error = LLVMOrcCreateLLJIT(jit, builder);
#endif
    if(error) return error;
    error = detail::bind_runtime_symbols(*jit);
    if(error) {
        if(auto dispose_error = LLVMOrcDisposeLLJIT(*jit)) LLVMConsumeError(dispose_error);
        *jit = nullptr;
    }
    return error;
}

// Takes ownership of the module on both success and failure, like LLJIT's
// AddLLVMIRModule. On Windows, submit a complete object so ORC's responsibility
// set includes codegen-created COFF symbols (notably MSVC __real@ constants).
// LLVM 18's C API cannot set the custom layer's AutoClaimObjectSymbols flag.
inline LLVMErrorRef add_module_with_rt(LLVMOrcLLJITRef jit, LLVMOrcResourceTrackerRef rt,
    LLVMOrcThreadSafeModuleRef module, LLVMTargetMachineRef cached_machine = nullptr) {
#if defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64))
    struct Emission {
        LLVMOrcLLJITRef jit;
        LLVMTargetMachineRef cached_machine;
        LLVMMemoryBufferRef object;
    } emission{jit, cached_machine, nullptr};
    auto error = LLVMOrcThreadSafeModuleWithModuleDo(module,
        [](void *context, LLVMModuleRef ir) -> LLVMErrorRef {
            auto &out = *static_cast<Emission *>(context);
            LLVMTargetMachineRef machine = out.cached_machine;
            bool owned = false;
            char *message = nullptr;
            if(!machine) {
                const char *triple = LLVMOrcLLJITGetTripleString(out.jit);
                LLVMTargetRef target;
                if(LLVMGetTargetFromTriple(triple, &target, &message)) {
                    auto error = LLVMCreateStringError(message);
                    LLVMDisposeMessage(message);
                    return error;
                }
                char *cpu = LLVMGetHostCPUName(), *features = LLVMGetHostCPUFeatures();
                machine = LLVMCreateTargetMachine(target, triple, cpu, features,
                    LLVMCodeGenLevelDefault, LLVMRelocDefault, LLVMCodeModelJITDefault);
                LLVMDisposeMessage(cpu);
                LLVMDisposeMessage(features);
                if(!machine) return LLVMCreateStringError("Unable to create Windows LLVM target machine");
                owned = true;
            }
            auto failed = LLVMTargetMachineEmitToMemoryBuffer(machine, ir, LLVMObjectFile, &message, &out.object);
            if(owned) LLVMDisposeTargetMachine(machine);
            if(!failed) return LLVMErrorSuccess;
            auto error = LLVMCreateStringError(message);
            LLVMDisposeMessage(message);
            return error;
        }, &emission);
    LLVMOrcDisposeThreadSafeModule(module);
    if(error) return error;
    return rt ? LLVMOrcLLJITAddObjectFileWithRT(jit, rt, emission.object)
              : LLVMOrcLLJITAddObjectFile(jit, LLVMOrcLLJITGetMainJITDylib(jit), emission.object);
#else
    (void)cached_machine;
    return rt ? LLVMOrcLLJITAddLLVMIRModuleWithRT(jit, rt, module)
              : LLVMOrcLLJITAddLLVMIRModule(jit, LLVMOrcLLJITGetMainJITDylib(jit), module);
#endif
}

inline LLVMErrorRef add_module(LLVMOrcLLJITRef jit, LLVMOrcThreadSafeModuleRef module) {
    return add_module_with_rt(jit, nullptr, module, nullptr);
}

inline LLVMErrorRef run_passes(LLVMModuleRef module, const char *pipeline, LLVMTargetMachineRef machine) {
    auto options = LLVMCreatePassBuilderOptions();
    auto execute = [&] { return LLVMRunPasses(module, pipeline, machine, options); };
    // The first pass manager constructs process-wide LLVM timer state. Publish
    // it before independent VMs enter the pass manager concurrently.
    static std::once_flag first_pipeline;
    LLVMErrorRef err = nullptr;
    bool ran_first = false;
    std::call_once(first_pipeline, [&] {
        err = execute();
        ran_first = true;
    });
    if (!ran_first) err = execute();
    LLVMDisposePassBuilderOptions(options);
    return err;
}

inline LLVMErrorRef run_o1_passes(LLVMModuleRef module, LLVMTargetMachineRef machine = nullptr) {
    return run_passes(module, "function(sroa,early-cse,simplifycfg)", machine);
}

inline LLVMErrorRef run_o2_passes(LLVMModuleRef module, LLVMTargetMachineRef machine = nullptr) {
    return run_passes(module, "default<O2>", machine);
}

struct SharedJit {
    LLVMOrcLLJITRef jit = nullptr;
    LLVMTargetMachineRef target_machine = nullptr;
    LLVMCodeGenOptLevel opt_level = LLVMCodeGenLevelNone;
    std::mutex mutex;
    uint64_t next_id = 0;
    bool math_bound = false;

    ~SharedJit() {
        if(target_machine) {
            LLVMDisposeTargetMachine(target_machine);
            target_machine = nullptr;
        }
        if(jit) {
            if(auto e = LLVMOrcDisposeLLJIT(jit)) LLVMConsumeError(e);
        }
    }

    // Must be called while holding mutex, or before sharing. Owned by SharedJit
    // and disposed deterministically during VM teardown (never in a TLS dtor,
    // which can run after LLVM-C.dll detaches on Windows).
    LLVMTargetMachineRef get_target_machine_locked() {
        if(target_machine || !jit) return target_machine;
        const char *triple = LLVMOrcLLJITGetTripleString(jit);
        LLVMTargetRef target = nullptr;
        char *message = nullptr;
        if(triple && !LLVMGetTargetFromTriple(triple, &target, &message)) {
            char *cpu = LLVMGetHostCPUName();
            char *features = LLVMGetHostCPUFeatures();
            target_machine = LLVMCreateTargetMachine(target, triple, cpu, features,
                opt_level, LLVMRelocDefault, LLVMCodeModelJITDefault);
            LLVMDisposeMessage(cpu);
            LLVMDisposeMessage(features);
        } else if(message) {
            LLVMDisposeMessage(message);
        }
        return target_machine;
    }

    LLVMErrorRef run_o1_passes(LLVMModuleRef module) {
        std::lock_guard<std::mutex> lock(mutex);
        return sqgi_llvm::run_o1_passes(module, get_target_machine_locked());
    }

    LLVMErrorRef run_o2_passes(LLVMModuleRef module) {
        std::lock_guard<std::mutex> lock(mutex);
        return sqgi_llvm::run_o2_passes(module, get_target_machine_locked());
    }

    std::string unique_symbol(const char *prefix) {
        std::lock_guard<std::mutex> lock(mutex);
        return std::string(prefix) + "_" + std::to_string(++next_id);
    }

    void remove_rt(LLVMOrcResourceTrackerRef rt) {
        if(!rt) return;
        std::lock_guard<std::mutex> lock(mutex);
        if(auto e = LLVMOrcResourceTrackerRemove(rt)) LLVMConsumeError(e);
        LLVMOrcReleaseResourceTracker(rt);
    }
};

template <typename Context>
inline std::shared_ptr<SharedJit> get_or_create_shared_jit(Context &ctx, LLVMErrorRef *out_err) {
    if(out_err) *out_err = LLVMErrorSuccess;
    if(ctx.llvm_jit_owner) return *static_cast<std::shared_ptr<SharedJit> *>(ctx.llvm_jit_owner);
    auto shared = std::make_shared<SharedJit>();
    auto err = create_jit(&shared->jit, shared->opt_level);
    if(err) {
        if(out_err) *out_err = err;
        else LLVMConsumeError(err);
        return nullptr;
    }
    auto *holder = new std::shared_ptr<SharedJit>(shared);
    ctx.llvm_jit_owner = holder;
    ctx.llvm_jit_release = [](void *p) { delete static_cast<std::shared_ptr<SharedJit> *>(p); };
    return shared;
}
} // namespace sqgi_llvm

#endif
