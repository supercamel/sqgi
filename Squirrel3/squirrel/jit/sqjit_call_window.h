// Bounds available to a native call borrowing VM slots or an external array.
#ifndef _SQJIT_CALL_WINDOW_H_
#define _SQJIT_CALL_WINDOW_H_

#include "sqvm.h"
#include <stdint.h>

struct SQJitCallWindow {
    SQInteger capacity;
    SQInteger live;

    bool Fits(SQInteger slots, SQInteger live_slots) const
    {
        if(live_slots == -1) live_slots = slots;
        return slots > 0 && slots <= MAX_FUNC_STACKSIZE && slots <= capacity &&
            live_slots >= 0 && live_slots <= slots && live_slots <= live;
    }

    static SQJitCallWindow FromIndex(SQVM *v, SQInteger first)
    {
        if(first < 0 || (SQUnsignedInteger)first > v->_stack.size() || v->_top < 0) return {};
        return {(SQInteger)v->_stack.size() - first, first < v->_top ? v->_top - first : 0};
    }

    // On a foreign address, leave the caller's declared bounds intact. A
    // misaligned or one-past VM address has no usable slots.
    static bool Locate(SQVM *v, SQObjectPtr *stack, SQJitCallWindow &window)
    {
        if(!v || (uintptr_t)stack < (uintptr_t)v->_stack._vals) return false;
        const uintptr_t offset = (uintptr_t)stack - (uintptr_t)v->_stack._vals;
        if(offset > (uintptr_t)v->_stack.size() * sizeof(SQObjectPtr)) return false;
        window = offset % sizeof(SQObjectPtr) ? SQJitCallWindow{} : FromIndex(v, offset / sizeof(SQObjectPtr));
        return true;
    }
};

#endif
