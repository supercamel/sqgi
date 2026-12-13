/* Unique ownership of executable mappings/external resources, or borrowed stubs. */
#ifndef _SQJIT_CODE_H_
#define _SQJIT_CODE_H_
#include "squirrel.h"
#include <vector>
#include "sqjit_platform.h"
#if SQJIT_HAS_X64_NATIVE
#include <memory>
#endif
struct SQWeakRef;
struct SQObjectPtr;
SQWeakRef *sqjit_keep_weak_reference(std::vector<SQObjectPtr> &references, SQWeakRef *reference);

class SQJitCode {
public:
    SQJitCode() : entry(NULL), size(0), owner(NULL), dispose(NULL) {}
    ~SQJitCode();
    SQJitCode(const SQJitCode &) = delete;
    SQJitCode &operator=(const SQJitCode &) = delete;
    bool Install(const unsigned char *bytes, SQInteger length);
    bool Install(const unsigned char *bytes, SQInteger length, const std::vector<SQObjectPtr> &dependencies);
    void SetStub(void *stub);
    void SetExternal(void *code, void *resource, void (*release)(void *));
    void Reset();
#if SQJIT_HAS_X64_NATIVE
    // A shadow-owner miss can lazily install a version using canonical slots.
    std::unique_ptr<SQJitCode> checked_slots;
#endif
#if SQJIT_HAS_X64_NATIVE || SQJIT_HAS_EXTERNAL_NATIVE
    // A specialised loop can inline calls the whole-frame tier cannot.
    bool prefer_loop_entry = false;
#endif
    void RetainWeakReference(SQWeakRef *reference);
    void *Entry() const { return entry; }
    SQInteger MappedSize() const { return size; }
    explicit operator bool() const { return entry != NULL; }
private:
    void *entry;
    SQInteger size; // Zero for stubs/external code; positive for an owned mapping.
    void *owner;
    void (*dispose)(void *);
    std::vector<SQWeakRef *> weak_references;
};
#endif
