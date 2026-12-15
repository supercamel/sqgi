/* Specialize a hot foreach byte predicate into a 256-entry decision table.
 * The template contains no pointers into a closure or into a Squirrel array.
 * If a guard fails, the VM continues from the original entry point. */
#include "sqpcheader.h"
#include "sqfuncproto.h"
#include "sqvm.h"
#include "sqclosure.h"
#include "sqarray.h"
#include "sqstring.h"
#include "sqtable.h"
#include <limits>
#include <new>

namespace {
// Fold the boolean expression for one possible input. The allowed bytecode
// reads only the value register, integer literals and an optional array
// element. Scratch registers must be defined on the path that reads them.
bool continues(const SQFunctionProto *p, SQInteger head, SQInteger branch,
    int byte, bool element, SQInteger &outer, bool &lookup, bool &pass)
{
    const SQInstruction *code = p->_instructions;
    const int value = code[head]._arg2 + 1, first = value + 2;
    int slots[8] = {};
    auto read = [&](int r) { return r >= first && r < first + 8 ? slots[r-first] : 0; };
    // Zero denotes an undefined slot. 1 and 2 encode false and true.
    for(SQInteger ip = head + 2; ip < branch; ++ip) {
        const SQInstruction &i = code[ip];
        const int dst = i._arg0;
        if(dst < first || dst >= first + 8 || dst >= p->_stacksize) return false;
        int &out = slots[dst-first];
        if(i.op == _OP_LOADINT) {
            if(++ip >= branch) return false;
            const SQInstruction &cmp = code[ip];
            if(cmp._arg0 != dst || cmp._arg1 != dst || cmp._arg2 != value) return false;
            const SQInteger k = (SQInt32)i._arg1;
            bool result;
            if(cmp.op == _OP_CMP) {
                switch(cmp._arg3) {
                    case CMP_L: result = byte < k; break;
                    case CMP_LE: result = byte <= k; break;
                    case CMP_G: result = byte > k; break;
                    case CMP_GE: result = byte >= k; break;
                    default: return false;
                }
            } else if((cmp.op == _OP_EQ || cmp.op == _OP_NE) && !cmp._arg3) {
                result = (byte == k) == (cmp.op == _OP_EQ);
            } else return false;
            out = 1 + result;
        } else if(i.op == _OP_GETOUTER) {
            if(++ip >= branch || i._arg1 < 0 || i._arg1 >= p->_noutervalues ||
                (outer >= 0 && outer != i._arg1)) return false;
            const SQInstruction &get = code[ip];
            if(get.op != _OP_GET || get._arg0 != dst || get._arg1 != dst ||
               get._arg2 != value) return false;
            outer = i._arg1;
            lookup = true;
            out = 1 + element;
        } else if(i.op == _OP_MOVE || i.op == _OP_NOT) {
            int input = read(i._arg1);
            if(!input) return false;
            out = i.op == _OP_MOVE ? input : 3 - input;
        } else if(i.op == _OP_AND || i.op == _OP_OR) {
            int input = read(i._arg2);
            if(!input || i._arg1 <= 0 || i._arg1 >= branch - ip) return false;
            if((input == 2) == (i.op == _OP_OR)) {
                out = input;
                ip += i._arg1;
            }
        } else return false;
    }
    int result = read(code[branch]._arg0);
    pass = result == 1; // JZ returns to FOREACH.
    return result != 0;
}

bool literal_return(const SQInstruction *pair, int first, SQInteger size)
{
    return pair[0].op == _OP_LOADBOOL && pair[0]._arg0 >= first && pair[0]._arg0 < size &&
        pair[1].op == _OP_RETURN && pair[1]._arg0 == 1 && pair[1]._arg1 == pair[0]._arg0;
}


// Recognize foreach over the single input argument, optionally preceded by
// a type check or a type and nonempty check. Other prefixes can run code,
// change the argument or have additional exits, so leave them to the VM.
bool prefix(const SQFunctionProto *p, SQInteger h, SQByteScan &scan)
{
    auto code = p->_instructions;
    if((h != 1 && h != 6 && h != 11) || code[h]._arg0 != 1 || code[h]._arg2 != 2 ||
       code[h-1].op != _OP_LOADNULLS || code[h-1]._arg0 != 2 || code[h-1]._arg1 != 3)
        return false;
    if(h == 1) return true;
    auto literal = [&](SQInteger index, const SQChar *s, SQInteger len) {
        return index >= 0 && index < p->_nliterals && sq_type(p->_literals[index]) == OT_STRING &&
            _string(p->_literals[index])->_len == len && scstrcmp(_stringval(p->_literals[index]), s) == 0;
    };
    if(code[0].op != _OP_TYPEOF || code[0]._arg0 != 2 || code[0]._arg1 != 1 ||
       code[1].op != _OP_NE || code[1]._arg0 != 2 || code[1]._arg2 != 2 ||
       !code[1]._arg3 || !literal(code[1]._arg1, _SC("string"), 6) ||
       code[h-4].op != _OP_JZ || code[h-4]._arg0 != 2 || code[h-4]._arg1 != 2 ||
       !literal_return(code+h-3, 2, p->_stacksize)) return false;
    if(h == 6) return true;
    if(code[2].op != _OP_OR || code[2]._arg0 != 2 || code[2]._arg2 != 2 || code[2]._arg1 != 4 ||
       code[3].op != _OP_PREPCALLK || code[3]._arg0 != 3 || code[3]._arg2 != 1 ||
       code[3]._arg3 != 4 || !literal(code[3]._arg1, _SC("len"), 3) ||
       code[4].op != _OP_CALL || code[4]._arg0 != 3 || code[4]._arg1 != 3 ||
       code[4]._arg2 != 4 || code[4]._arg3 != 1 ||
       code[5].op != _OP_NOT || code[5]._arg0 != 3 || code[5]._arg1 != 3 ||
       code[6].op != _OP_MOVE || code[6]._arg0 != 2 || code[6]._arg1 != 3) return false;
    scan.length_key = code[3]._arg1;
    scan.empty = code[h-3]._arg1 != 0;
    return true;
}

}

bool SQByteScan::Run(SQClosure *cl, const SQString *str, bool &accepted,
                     SQInteger &n, SQArray *&accessed) const
{
    accessed = NULL;
    if(outer < 0) {
        while(n < str->_len && accept[(unsigned char)str->_val[n]]) ++n;
    } else {
        // A shared prototype can close over a different set on every call.
        const SQObjectPtr &lookup = *_outer(cl->_outervalues[outer])->_valptr;
        if(sq_type(lookup) != OT_ARRAY) return false;
        SQArray *a = _array(lookup);
        for(; n < str->_len; ++n) {
            const unsigned char c = (unsigned char)str->_val[n];
            const unsigned char rule = accept[c];
            unsigned bit = AcceptFalse;
            if(rule & ReadsArray) {
                // A read is observable even when the predicate would reject
                // both values. Preserve bounds errors and non-Boolean values.
                if(c >= a->Size() || sq_type(a->_values[c]) != OT_BOOL)
                    return false;
                accessed = a;
                if(_integer(a->_values[c])) bit = AcceptTrue;
            }
            if(!(rule & bit)) break;
        }
    }
    accepted = n == str->_len;
    if(!accepted) ++n;
    return true;
}

// GET and PREPCALLK both replace temp_reg. A final release could run a hook
// that changes the predicate's array, or invalidate an observable weakref.
static bool can_replace_temp(const SQObjectPtr &temp)
{
    return !ISREFCOUNTED(sq_type(temp)) || _refcounted(temp)->_uiRef > 1 ||
        (sq_type(temp) == OT_STRING && !_refcounted(temp)->_weakref);
}

// The interpreter has already entered the frame. On a repeated call, use
// the plan learned at FOREACH to skip the type and length checks as well.
// Keep the original literal return and normal frame teardown.
void SQByteScan::TryEntry(SQVM *vm, SQClosure *cl) const
{
    SQObjectPtr *stack = vm->Registers();
    if(vm->_debughook || sq_type(stack[1]) != OT_STRING) return;
    SQFunctionProto *p = cl->_function;
    for(SQInteger i = 2; i < p->_stacksize; ++i)
        if(ISREFCOUNTED(sq_type(stack[i]))) return;

    if(length_key >= 0) {
        // The delegate can change even after the scan has been cached.
        auto *methods = _table(vm->_sharedstate->_string_default_delegate);
        auto *slot = methods->GetRawSlot(p->_literals[length_key]);
        if(!slot || sq_type(*slot) != OT_NATIVECLOSURE ||
           !_nativeclosure(*slot)->IsLengthFor(OT_STRING)) return;
    }

    const SQString *str = _string(stack[1]);
    SQInteger inspected = 0;
    SQArray *accessed;
    bool accepted;
    if(!Run(cl, str, accepted, inspected, accessed)) return;
    if(accessed || length_key >= 0) {
        if(!can_replace_temp(vm->temp_reg)) return;
        if(accessed) vm->temp_reg = accessed;
        else vm->temp_reg = stack[3]; // previous method slot from PREPCALLK
    }

    const auto loop = p->_instructions + head;
    if(!str->_len && length_key >= 0) vm->ci->_ip = loop - 3;
    else vm->ci->_ip = loop + 1 + loop->_arg1 - (accepted ? 0 : 3);
}

// The prefix, including any overridden len(), has already executed. Only
// skip the loop itself, then execute its original literal return bytecode.
bool SQByteScan::TryLoop(SQVM *vm, SQClosure *cl, int &jump)
{
    SQFunctionProto *p = cl->_function;
    const SQByteScan *scan = Get(p);
    if(!scan || vm->ci->_ip != p->_instructions + scan->head + 1) return false;
    auto stack = vm->_stack._vals + vm->_stackbase;
    // The skipped instructions may overwrite scratch registers. Let the
    // interpreter handle any observable reference releases in those slots.
    for(SQInteger i = 5; i < p->_stacksize; ++i)
        if(ISREFCOUNTED(sq_type(stack[i]))) return false;

    bool accepted;
    // If a live scratch slot forced a normal first iteration, the loop
    // index now identifies the unprocessed suffix. Never replay a read.
    SQInteger inspected = sq_type(stack[4]) == OT_NULL ? 0 : 1;
    SQArray *accessed;
    const SQString *str = _string(stack[1]);
    if(inspected >= str->_len || !scan->Run(cl, str, accepted, inspected, accessed)) return false;
    if(accessed) {
        if(!can_replace_temp(vm->temp_reg)) return false;
        vm->temp_reg = accessed;
    }
    jump = p->_instructions[scan->head]._arg1 - (accepted ? 0 : 3);
    return true;
}

const SQByteScan *SQByteScan::Get(SQFunctionProto *p)
{
    if(p->_byte_scan_checked) return p->_byte_scan.get();
    p->_byte_scan_checked = true;
    if(sizeof(SQChar) != 1 || p->_bgenerator || p->_varparams || p->_nparameters != 2 ||
       p->_ndefaultparams || p->_ninstructions > 96) return NULL;
    const SQInstruction *code = p->_instructions;
    SQInteger h = 0;
    while(h < p->_ninstructions && code[h].op != _OP_FOREACH) ++h;
    if(h == p->_ninstructions || code[h]._arg1 < 7 || code[h]._arg1 > 40) return NULL;
    const SQInteger end = h + 1 + code[h]._arg1, branch = end - 4;
    if(end + 1 >= p->_ninstructions || p->_stacksize < 6 ||
       code[h+1].op != _OP_POSTFOREACH ||
       code[branch].op != _OP_JZ || code[branch]._arg1 != h - branch - 1 ||
       !literal_return(code+branch+1, 5, p->_stacksize) ||
       code[end-1].op != _OP_JMP || code[end-1]._arg1 != h - end ||
       !literal_return(code+end, 2, p->_stacksize)) return NULL;

    SQByteScan scan;
    scan.head = h;
    scan.passed = scan.empty = code[end]._arg1 != 0;
    scan.failed = code[branch+1]._arg1 != 0;
    if(!prefix(p, h, scan)) return NULL;
    for(int c = 0; c < 256; ++c) {
        bool no, yes, lookup = false;
        if(!continues(p,h,branch,c,false,scan.outer,lookup,no) ||
           !continues(p,h,branch,c,true,scan.outer,lookup,yes)) return NULL;
        scan.accept[c] = (no ? AcceptFalse : 0) | (yes ? AcceptTrue : 0) | (lookup ? ReadsArray : 0);
    }
    p->_byte_scan.reset(new (std::nothrow) SQByteScan(scan));
    return p->_byte_scan.get();
}

// Recognize either
//   (s[i] << 16) | (s[p+k] << 8) | s[p+k+1]
// or
//   s[i] | (s[p+k] << 8) | (s[p+k+1] << 16)
// including shorter and longer words. Each extra byte costs six opcodes
// (the last big-endian byte uses the first byte's two shift opcodes).
unsigned char SQByteLoad::Match(const SQFunctionProto *p, SQInteger at)
{
    if(sizeof(SQChar) != 1 || at < 0 || at > p->_ninstructions - 7) return 0;
    const auto *c = p->_instructions + at;
    const int r = c[0]._arg0, s = c[0]._arg1, t = r+1;
    if(c[0].op != _OP_GET || s < 0 || s >= r || c[0]._arg2 >= p->_stacksize ||
       t >= p->_stacksize || c[1].op != _OP_LOADINT || c[1]._arg0 != t) return 0;
    auto bit = [](const SQInstruction &op, int dst, int kind) {
        return op.op == _OP_BITW && op._arg3 == kind && op._arg0 == dst &&
               op._arg1 == dst+1 && op._arg2 == dst;
    };
    const bool le = c[2].op == _OP_ADD;
    const int bits = c[1]._arg1, maxBytes = sizeof(SQInteger);
    if(!le && (!bit(c[2], r, BW_SHIFTL) || bits < 8 || bits >= maxBytes*8 || bits%8))
        return 0;
    const int limit = le ? maxBytes : 1 + bits/8;
    if(!le && p->_ninstructions-at <= 6*(limit-1)) return 0;
    if((le || limit > 2) && t+1 >= p->_stacksize) return 0;
    const auto *start = c + (le ? 1 : 3);
    const int pos = start[1]._arg2;
    if(pos >= r) return 0;
    int n = 1;
    for(; n < limit && p->_ninstructions-at > 6*n; ++n) {
        const auto *a = start + 6*(n-1);
        const int shift = 8*(le ? n : limit-1-n);
        if(a[0].op != _OP_LOADINT || a[0]._arg0 != t ||
           (long long)a[0]._arg1 != (long long)start->_arg1 + n-1 ||
           a[1].op != _OP_ADD || a[1]._arg0 != t || a[1]._arg1 != t || a[1]._arg2 != pos ||
           a[2].op != _OP_GET || a[2]._arg0 != t || a[2]._arg1 != s || a[2]._arg2 != t ||
           (shift && (a[3].op != _OP_LOADINT || a[3]._arg0 != t+1 ||
                      a[3]._arg1 != shift || !bit(a[4], t, BW_SHIFTL))) ||
           !bit(a[shift ? 5 : 3], r, BW_OR)) break;
    }
    if(n < 2 || (!le && n != limit)) return 0;
    return (unsigned char)(n | (le ? Little : 0));
}

// GET has one spare operand. Recompute its hint from the final instructions
// for both compiled and deserialized code, never trusting a hint on disk.
// The original instructions remain available for single stepping and guards.
void SQByteLoad::Prepare(SQFunctionProto *p)
{
    for(SQInteger at = 0; at < p->_ninstructions; ++at) {
        auto &op = p->_instructions[at];
        if(op.op == _OP_GET) op._arg3 = Match(p, at);
    }
}

SQInteger SQByteLoad::Decode(const SQChar *bytes) const
{
    SQUnsignedInteger result = 0;
    for(int i = 0; i < width; ++i)
        result = (result << 8) | (unsigned char)bytes[little ? width-1-i : i];
    return (SQInteger)result;
}

int SQByteLoad::Try(const SQInstruction *c, SQObjectPtr *stack, SQInteger first) const
{
    const auto *offset = c + (little ? 1 : 3);
    const auto &source = stack[c->_arg1], &pos = stack[offset[1]._arg2];
    const int n = width;
    if(sq_type(source) != OT_STRING || sq_type(pos) != OT_INTEGER || first < 0 ||
       first > _string(source)->_len - n ||
       (SQUnsignedInteger)_integer(pos) + (SQUnsignedInteger)offset->_arg1 !=
           (SQUnsignedInteger)first + 1) return 0;

    // The first GET may have released the old VM temporary. Validate
    // the actual value and source after that release before folding.
    const auto *bytes = _stringval(source) + first;
    auto dst = stack + c->_arg0;
    if(sq_type(dst[0]) != OT_INTEGER || _integer(dst[0]) != (unsigned char)bytes[0]) return 0;

    // A previous call can leave a copy of its receiver in scratch. Only
    // discard a reference when a register outside the writes keeps it live.
    const bool shifted = little || n > 2;
    for(int j = 1; j <= (shifted ? 2 : 1); ++j) {
        if(!ISREFCOUNTED(sq_type(dst[j]))) continue;
        auto live = stack;
        while(live != dst && (sq_type(*live) != sq_type(dst[j]) ||
              _refcounted(*live) != _refcounted(dst[j]))) ++live;
        if(live == dst) return 0;
    }
    const int lastShift = little ? 8*(n-1) : 0;
    dst[0] = Decode(bytes);
    dst[1] = (SQInteger)((SQUnsignedInteger)(unsigned char)bytes[n-1] << lastShift);
    if(shifted) dst[2] = (SQInteger)(little ? lastShift : 8);
    return n;
}

// Match a checked positional fold over a byte string. Only match the path
// where every digit is in range and acc * radix + digit fits the limit.
// JZ skips the caller's error branches, which can contain arbitrary code.
static bool checked_integer_fold(const SQFunctionProto *p, const SQInstruction *h)
{
    const int span = h->_arg1;
    if(sizeof(SQChar) != 1 || span < 19 || span >= p->_ninstructions - (h - p->_instructions) - 1 ||
       p->_bgenerator || h[1].op != _OP_POSTFOREACH) return false;

    // FOREACH uses three contiguous registers, followed by the digit
    // and two temporary registers. Inputs must survive all those writes.
    const int text = h->_arg0, index = h->_arg2, digit = index+3, a = digit+1, b = digit+2;
    const int outer = h[2]._arg1, base = h[7]._arg1;
    const int acc = h[span-1]._arg0;
    if(b >= p->_stacksize || text >= index || base < 0 || base >= index ||
       acc >= index || acc == base || outer < 0 || outer >= p->_noutervalues) return false;
    auto match = [](const SQInstruction &op, int tag, int dst, int rhs, int lhs=0, int kind=0) {
        return op.op == tag && op._arg0 == dst && op._arg1 == rhs &&
               op._arg2 == lhs && op._arg3 == kind;
    };
    // d = map[byte], d < 0 || d >= radix
    if(!match(h[2], _OP_GETOUTER, digit, outer) || !match(h[3], _OP_GET, digit, digit, index+1) ||
       !match(h[4], _OP_LOADINT, a, 0) || !match(h[5], _OP_CMP, a, a, digit, CMP_L) ||
       !match(h[6], _OP_OR, a, 2, a) || !match(h[7], _OP_CMP, b, base, digit, CMP_GE) ||
       !match(h[8], _OP_MOVE, a, b) || h[9].op != _OP_JZ || h[9]._arg0 != a ||
       h[9]._arg1 < 0 || h[9]._arg1 > span-19) return false;

    const SQInstruction *check = h + 10 + h[9]._arg1;
    const int limit = check[0]._arg1;
    // d > limit || acc > (limit - d) / radix
    if(limit < 0 || limit >= index || limit == acc ||
       !match(check[0], _OP_CMP, a, limit, digit, CMP_G) ||
       !match(check[1], _OP_OR, a, 4, a) || !match(check[2], _OP_SUB, b, digit, limit) ||
       !match(check[3], _OP_DIV, b, base, b) || !match(check[4], _OP_CMP, b, b, acc, CMP_G) ||
       !match(check[5], _OP_MOVE, a, b) || check[6].op != _OP_JZ || check[6]._arg0 != a ||
       check[6]._arg1 != h+span-2 - (check+7) ||
       !match(h[span-2], _OP_MUL, a, base, acc) || !match(h[span-1], _OP_ADD, acc, digit, a) ||
       h[span].op != _OP_JMP || h[span]._arg1 != -span-1) return false;

    return true;
}

bool SQByteScan::TryIntegerFold(SQVM *vm, SQClosure *cl)
{
    SQFunctionProto *p = cl->_function;
    const SQInstruction *h = vm->ci->_ip - 1;
    const SQInteger ip = h - p->_instructions;
    // Cache only the checked bytecode location. Closures can share code
    // while having different captured arrays, bounds and element types.
    if(p->_integer_fold_ip != ip) {
        if(!checked_integer_fold(p, h)) return false;
        if(ip <= std::numeric_limits<SQInt32>::max()) p->_integer_fold_ip = (SQInt32)ip;
    }
    const int text = h->_arg0, index = h->_arg2, digit = index+3, a = digit+1, b = digit+2;
    const int outer = h[2]._arg1, base = h[7]._arg1;
    const int limit = h[10+h[9]._arg1]._arg1, acc = h[h->_arg1-1]._arg0;
    auto *stack = vm->_stack._vals + vm->_stackbase;
    if(sq_type(cl->_outervalues[outer]) != OT_OUTER) return false;
    const auto &map = *_outer(cl->_outervalues[outer])->_valptr;
    if(sq_type(map) != OT_ARRAY || sq_type(stack[acc]) != OT_INTEGER ||
       sq_type(stack[limit]) != OT_INTEGER || sq_type(stack[base]) != OT_INTEGER) return false;
    // Scratch slots can still hold strings from the caller. Releasing a
    // string with no weak references cannot run code or change the map.
    for(int i = index; i <= b; ++i) {
        const auto &slot = stack[i];
        if(ISREFCOUNTED(sq_type(slot)) &&
           (sq_type(slot) != OT_STRING || _string(slot)->_weakref)) return false;
    }
    if(ISREFCOUNTED(sq_type(vm->temp_reg)) && _refcounted(vm->temp_reg)->_uiRef <= 1) return false;

    const auto *s = _string(stack[text]);
    const auto *array = _array(map);
    const SQInteger radix = _integer(stack[base]), bound = _integer(stack[limit]);
    SQInteger n = _integer(stack[acc]), d = 0;
    if(s->_len <= 0 || n < 0 || bound < 0 || radix <= 0) return false;
    // Split the bound once. Passing this test makes the signed multiply
    // and addition safe even when the bound is the largest SQInteger.
    const SQInteger cutoff = bound / radix, last = bound % radix;
    for(SQInteger i = 0; i < s->_len; ++i) {
        const unsigned char c = (unsigned char)s->_val[i];
        if(c >= array->Size() || sq_type(array->_values[c]) != OT_INTEGER) return false;
        d = _integer(array->_values[c]);
        if(d < 0 || d >= radix || n > cutoff || (n == cutoff && d > last)) return false;
        n = n * radix + d;
    }

    // Commit only after the entire string passed. GET swaps the captured
    // array into temp_reg. Reproduce the final iteration's scratch values.
    vm->temp_reg = map;
    stack[acc] = n;
    stack[index] = s->_len - 1;
    stack[index+1] = (SQInteger)(unsigned char)s->_val[s->_len-1];
    stack[index+2] = s->_len;
    stack[digit] = d;
    stack[a] = n - d;
    stack[b] = false;
    return true;
}
