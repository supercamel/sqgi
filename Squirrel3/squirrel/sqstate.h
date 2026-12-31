/*  see copyright notice in squirrel.h */
#ifndef _SQSTATE_H_
#define _SQSTATE_H_

#include "squtils.h"
#include "sqobject.h"
struct SQString;
struct SQTable;
//max number of character for a printed number
#define NUMBER_MAX_CHAR 50

struct SQStringTable
{
    SQStringTable(SQSharedState*ss);
    ~SQStringTable();
    SQString *Add(const SQChar *,SQInteger len);
    SQString *Append(SQString *,const SQChar *,SQInteger len);
    void Remove(SQString *);
private:
    void Resize(SQInteger size);
    void AllocNodes(SQInteger size);
    SQString **_strings;
    SQUnsignedInteger _numofslots;
    SQUnsignedInteger _slotused;
    SQSharedState *_sharedstate;
};

struct RefTable {
    struct RefNode {
        SQObjectPtr obj;
        SQUnsignedInteger refs;
        struct RefNode *next;
    };
    RefTable();
    ~RefTable();
    void AddRef(SQObject &obj);
    SQBool Release(SQObject &obj);
    SQUnsignedInteger GetRefCount(SQObject &obj);
#ifndef NO_GARBAGE_COLLECTOR
    void Mark(SQCollectable **chain);
#endif
    void Finalize();
private:
    RefNode *Get(SQObject &obj,SQHash &mainpos,RefNode **prev,bool add);
    RefNode *Add(SQHash mainpos,SQObject &obj);
    void Resize(SQUnsignedInteger size);
    void AllocNodes(SQUnsignedInteger size);
    SQUnsignedInteger _numofslots;
    SQUnsignedInteger _slotused;
    RefNode *_nodes;
    RefNode *_freelist;
    RefNode **_buckets;
};

#define ADD_STRING(ss,str,len) ss->_stringtable->Add(str,len)
#define REMOVE_STRING(ss,bstr) ss->_stringtable->Remove(bstr)

struct SQObjectPtr;

struct SQJitContext;

// Small transient allocations are common in string and container operations.
// Keep a bounded number of dead blocks per shared state. No live object,
// weak reference or GC link survives a trip through the cache.
class SQSmallBlocks {
    struct Block { Block *next; };
    struct Bin { Block *head; unsigned count; };
    // Larger call frames and hash tables grow geometrically. Cache their
    // exact sizes without rounding up arbitrary strings or userdata.
    enum { Step = 16, Small = 640, LargeStep = 128, MaxBytes = 1280,
           SmallBins = Small / Step, Bins = SmallBins + (MaxBytes - Small) / LargeStep };
    static unsigned Index(SQUnsignedInteger bytes) {
        if(bytes && bytes <= Small) return (unsigned)((bytes-1) / Step);
        if(bytes > Small && bytes <= MaxBytes && bytes % LargeStep == 0)
            return SmallBins + (unsigned)((bytes-Small) / LargeStep) - 1;
        return Bins;
    }
    Bin bins[Bins] = {};
public:
    SQSmallBlocks() = default;
    SQSmallBlocks(const SQSmallBlocks &) = delete;
    SQSmallBlocks &operator=(const SQSmallBlocks &) = delete;
    ~SQSmallBlocks();
    static SQUnsignedInteger Capacity(SQUnsignedInteger bytes) {
        return bytes <= Small ? (bytes + Step-1) & ~SQUnsignedInteger(Step-1) : bytes;
    }
    void *Take(SQUnsignedInteger bytes) {
        const unsigned i = Index(bytes);
        if(i < Bins) {
            Bin &bin = bins[i];
            if(bin.head) {
                Block *b = bin.head;
                bin.head = b->next;
                --bin.count;
                return b;
            }
        }
        return sq_vm_malloc(Capacity(bytes));
    }
    void Put(void *storage, SQUnsignedInteger bytes) {
        const unsigned i = Index(bytes);
        if(i < Bins) {
            Bin &bin = bins[i];
            // At most 208,000 bytes per shared state, allocated on demand.
            if(bin.count < (bytes <= 160 ? 32u : bytes <= Small ? 8u : 16u)) {
                bin.head = new (storage) Block{bin.head};
                ++bin.count;
                return;
            }
        }
        sq_vm_free(storage, Capacity(bytes));
    }
};

struct SQSharedState
{
#ifdef SQ_ENABLE_JIT
    SQJitContext *_jit_context;
#endif
    // Declared before object fields so it is drained after their destructors.
    SQSmallBlocks _blocks;
    SQSharedState();
    ~SQSharedState();
    void Init();
public:
    SQChar* GetScratchPad(SQInteger size);
    SQInteger GetMetaMethodIdxByName(const SQObjectPtr &name);
#ifndef NO_GARBAGE_COLLECTOR
    SQInteger CollectGarbage(SQVM *vm);
    void RunMark(SQVM *vm,SQCollectable **tchain);
    SQInteger ResurrectUnreachable(SQVM *vm);
    static void MarkObject(SQObjectPtr &o,SQCollectable **chain);
#endif
    SQObjectPtrVec *_metamethods;
    SQObjectPtr _metamethodsmap;
    SQObjectPtrVec *_systemstrings;
    SQObjectPtrVec *_types;
    SQStringTable *_stringtable;
    RefTable _refs_table;
    SQObjectPtr _registry;
    SQObjectPtr _consts;
    SQObjectPtr _constructoridx;
#ifndef NO_GARBAGE_COLLECTOR
    SQCollectable *_gc_chain;
#endif
    // Async calls can suspend several children at once. Keep only cleared
    // slot storage, never threads, call frames or closures. Bound the cache
    // to 512 KiB on builds with 16-byte slots.
    enum { ChildStackSlots = 1024, MaxSpareStacks = 32 };
    SQObjectPtrVec _spare_stacks[MaxSpareStacks];
    unsigned _spare_count = 0;
    SQObjectPtr _root_vm;
    SQObjectPtr _table_default_delegate;
    static const SQRegFunction _table_default_delegate_funcz[];
    SQObjectPtr _array_default_delegate;
    SQObjectPtr _array_len_key;
    SQObjectPtr _array_append_key;
    SQObjectPtr _array_push_key;
    SQObjectPtr _array_len_closure;
    SQObjectPtr _array_append_closure;
    SQObjectPtr _array_push_closure;
    SQObjectPtr _empty_string;
    SQObjectPtr _ascii_char_strings[128];
    SQObjectPtr _small_int_strings[100];
    const SQObjectPtr &InitEmptyString();
    const SQObjectPtr &InitAsciiCharString(unsigned char c);
    const SQObjectPtr &InitSmallIntString(SQInteger n);
    inline const SQObjectPtr &GetEmptyString() {
        return sq_type(_empty_string) == OT_STRING ? _empty_string : InitEmptyString();
    }
    inline const SQObjectPtr &GetAsciiCharString(unsigned char c) {
        const SQObjectPtr &slot = _ascii_char_strings[c];
        return sq_type(slot) == OT_STRING ? slot : InitAsciiCharString(c);
    }
    inline const SQObjectPtr &GetSmallIntString(SQInteger n) {
        const SQObjectPtr &slot = _small_int_strings[n];
        return sq_type(slot) == OT_STRING ? slot : InitSmallIntString(n);
    }
    static const SQRegFunction _array_default_delegate_funcz[];
    SQObjectPtr _string_default_delegate;
    static const SQRegFunction _string_default_delegate_funcz[];
    SQObjectPtr _number_default_delegate;
    static const SQRegFunction _number_default_delegate_funcz[];
    SQObjectPtr _generator_default_delegate;
    static const SQRegFunction _generator_default_delegate_funcz[];
    SQObjectPtr _closure_default_delegate;
    static const SQRegFunction _closure_default_delegate_funcz[];
    SQObjectPtr _thread_default_delegate;
    static const SQRegFunction _thread_default_delegate_funcz[];
    SQObjectPtr _class_default_delegate;
    static const SQRegFunction _class_default_delegate_funcz[];
    SQObjectPtr _instance_default_delegate;
    static const SQRegFunction _instance_default_delegate_funcz[];
    SQObjectPtr _weakref_default_delegate;
    static const SQRegFunction _weakref_default_delegate_funcz[];

    SQCOMPILERERROR _compilererrorhandler;
    SQPRINTFUNCTION _printfunc;
    SQPRINTFUNCTION _errorfunc;
    bool _bytecode_optimization; // Internal switch for differential compiler tests.
    bool _debuginfo;
    bool _notifyallexceptions;
    SQUnsignedInteger _jit_class_epoch;
    SQUnsignedInteger _jit_member_epoch;
    SQUserPointer _foreignptr;
    SQRELEASEHOOK _releasehook;
    void *_async_pending;
private:
    SQChar *_scratchpad;
    SQInteger _scratchpadsize;
};

#define _sp(s) (_sharedstate->GetScratchPad(s))
#define _spval (_sharedstate->GetScratchPad(-1))

#define _table_ddel     _table(_sharedstate->_table_default_delegate)
#define _array_ddel     _table(_sharedstate->_array_default_delegate)
#define _string_ddel    _table(_sharedstate->_string_default_delegate)
#define _number_ddel    _table(_sharedstate->_number_default_delegate)
#define _generator_ddel _table(_sharedstate->_generator_default_delegate)
#define _closure_ddel   _table(_sharedstate->_closure_default_delegate)
#define _thread_ddel    _table(_sharedstate->_thread_default_delegate)
#define _class_ddel     _table(_sharedstate->_class_default_delegate)
#define _instance_ddel  _table(_sharedstate->_instance_default_delegate)
#define _weakref_ddel   _table(_sharedstate->_weakref_default_delegate)

bool CompileTypemask(SQIntVec &res,const SQChar *typemask);
void sq_async_pending_destroy(SQSharedState *ss);
#ifndef NO_GARBAGE_COLLECTOR
void sq_async_pending_mark(SQSharedState *ss, SQCollectable **chain);
#endif


// Only runtime vectors opt in. Compiler and other vectors keep their
// original allocator and layout.
struct SQRuntimeStorage {
    explicit SQRuntimeStorage(SQSharedState *ss) : state(ss) {}
    void *Take(SQUnsignedInteger bytes) {
        return state ? state->_blocks.Take(bytes) : sq_vm_malloc(bytes);
    }
    void Put(void *ptr, SQUnsignedInteger bytes) {
        if(state) state->_blocks.Put(ptr, bytes);
        else sq_vm_free(ptr, bytes);
    }
    SQSharedState *state;
};

// Non-GC containers do not carry a shared state.
#ifndef NO_GARBAGE_COLLECTOR
#define SQ_CONTAINER_ALLOC(ss, bytes) ((ss)->_blocks.Take(bytes))
#define SQ_CONTAINER_FREE(ss, ptr, bytes) ((ss)->_blocks.Put(ptr, bytes))
#else
#define SQ_CONTAINER_ALLOC(ss, bytes) sq_vm_malloc(bytes)
#define SQ_CONTAINER_FREE(ss, ptr, bytes) sq_vm_free(ptr, bytes)
#endif

#endif //_SQSTATE_H_
