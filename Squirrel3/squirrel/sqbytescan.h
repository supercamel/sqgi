#ifndef _SQBYTESCAN_H_
#define _SQBYTESCAN_H_

struct SQFunctionProto;
struct SQClosure;
struct SQObjectPtr;
struct SQString;
struct SQArray;
struct SQVM;
struct SQInstruction;

// Fixed-width words assembled from consecutive string bytes. The first
// GET may use an independently computed index, checked at run time.
struct SQByteLoad {
    enum { Little = 0x80 };
    explicit SQByteLoad(unsigned char hint) : width(hint & ~Little), little((hint & Little) != 0) {}
    int width;
    bool little;

    static void Prepare(SQFunctionProto *p);
    static unsigned char Match(const SQFunctionProto *p, SQInteger at);
    SQInteger Decode(const SQChar *bytes) const;
    // Called immediately after a scalar GET with no observable releases.
    int Try(const SQInstruction *code, SQObjectPtr *stack, SQInteger first) const;
};

// Analysis of a side-effect-free byte predicate. No references to a closure,
// mutable lookup array, VM or generated code are retained.
struct SQByteScan {
    enum { AcceptFalse = 1, AcceptTrue = 2, ReadsArray = 4 };
    SQInteger outer = -1, length_key = -1, head = -1;
    bool passed, failed, empty;
    unsigned char accept[256];

    static const SQByteScan *Get(SQFunctionProto *p);
    // inspected starts at the first unprocessed byte. On success it includes
    // the final byte that determined the result.
    bool Run(SQClosure *closure, const SQString *s, bool &accepted,
             SQInteger &inspected, SQArray *&accessed) const;
    static bool TryIntegerFold(SQVM *vm, SQClosure *closure);
    void TryEntry(SQVM *vm, SQClosure *closure) const;
    static bool TryLoop(SQVM *vm, SQClosure *closure, int &jump);
};
#endif
