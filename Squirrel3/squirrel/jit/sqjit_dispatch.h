// Checked dispatch for bytecode sites that remain in the VM between native calls.
#ifndef SQJIT_DISPATCH_H
#define SQJIT_DISPATCH_H

#include <cstdint>
#include "sqfuncproto.h"
#include "sqtable.h"

void sqjit_try_number_call(SQVM *vm, const SQInstruction &prep);

struct SQJitDispatch {
    // Direct-mapped by bytecode address. A collision or recycled address can
    // only change the first slot probed. No object or node survives a lookup.
    static constexpr unsigned size = 8192;
    uint16_t slots[size] = {};

    uint16_t &Hint(const SQInstruction *next) {
        return slots[(reinterpret_cast<uintptr_t>(next) / sizeof(SQInstruction)) & (size - 1)];
    }
    void Learn(const SQInstruction *next, const SQMemberCache *cache) {
        if(cache && cache->_kind == SQ_MEMBER_CACHE_TABLE_SLOT &&
           (SQUnsignedInteger)cache->_index < UINT16_MAX)
            Hint(next) = (uint16_t)(cache->_index + 1);
    }
    bool Read(const SQInstruction *next, const SQObjectPtr &self, const SQObjectPtr &key, SQObjectPtr &out) {
        if(sq_type(self) != OT_TABLE || sq_type(key) != OT_STRING) return false;
        const SQInteger slot = (SQInteger)Hint(next) - 1;
        return _table(self)->GetCachedSlot(slot, key, out);
    }
};

#endif
