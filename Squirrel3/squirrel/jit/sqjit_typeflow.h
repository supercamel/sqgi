/* Conservative representation checks shared by the native backends. */
#ifndef SQJIT_TYPEFLOW_H
#define SQJIT_TYPEFLOW_H
#include "sqbytecode.h"
#include "sqjit_value.h"
#include "sqfuncproto.h"

// Each definition records the type chosen by lowering, including guarded
// loads and intrinsic calls. Propagate those definitions through the CFG.
// A boxed VM value and a raw native pointer can denote the same object, but
// a join cannot use the pointer unless every incoming path initialized it.
class SQJitTypeFlow {
    using Mask = unsigned short;
    using Types = std::vector<Mask>;
    enum : Mask {
        Int = 1, Float = 2, Bool = 4, Boxed = 8, Array = 16, String = 32,
        VirtualArray = 64, Instance = 128, Table = 256, Class = 512, Closure = 1024,
        Conflict = 0xffff
    };
    const SQBytecodeAnalysis &_analysis;
    SQInteger _first, _last, _slots;
    Types _definitions;
    static Mask Tag(SQObjectType t) {
        return t == OT_INTEGER ? Int : t == OT_FLOAT ? Float : t == OT_BOOL ? Bool : Boxed;
    }
    static Mask Definition(const SQJitSlotState &s) {
        switch(s.kind) {
        case SQ_JIT_SLOT_ARRAY_PTR: return Array;
        case SQ_JIT_SLOT_STRING_PTR: return String;
        case SQ_JIT_SLOT_VIRTUAL_ARRAY: return VirtualArray;
        case SQ_JIT_SLOT_OBJECT_PTR:
            switch(s.object_ptr_observed_type) {
            case OT_INSTANCE: return Instance;
            case OT_TABLE: return Table;
            case OT_CLASS: return Class;
            case OT_CLOSURE: return Closure;
            case OT_STRING: return String;
            default: return Conflict; // Unknown representation, refuse if live.
            }
        default: return Tag(sqjit_scalar_type(s.kind));
        }
    }
public:
    SQJitTypeFlow(const SQBytecodeAnalysis &analysis, SQInteger first, SQInteger last, SQInteger slots)
        : _analysis(analysis), _first(first), _last(last), _slots(slots) {
        // Straight-line code has no joins. Avoid allocating one definition
        // vector per instruction on this common compilation path.
        for(SQInteger ip = first; ip <= last; ++ip) if(analysis.facts[ip].target >= 0) {
            _definitions.resize((last - first + 1) * slots, 0);
            break;
        }
    }

    template<class State> void Record(SQInteger ip, const State *state) {
        if(_definitions.empty()) return;
        for(SQInteger n = 0; n < _slots; ++n)
            if(_analysis.facts[ip].writes.test(n))
                _definitions[(ip - _first) * _slots + n] = Definition(state[n]);
    }

    bool Validate(SQFunctionProto *proto, SQObjectPtr *entry, SQInteger exit_ip = -1,
        const SQSlotSet &published = {}) const {
        const SQInteger count = _last - _first + 1;
        if(_definitions.empty()) return true;
        std::vector<Types> incoming(count + 1, Types(_slots, 0));
        std::vector<bool> reached(count + 1, false), queued(count + 1, false);
        std::vector<SQInteger> work;
        for(SQInteger n = 0; n < _slots; ++n)
            incoming[0][n] = exit_ip >= 0 || _first || n < proto->_nparameters ? Tag(sq_type(entry[n])) : Mask(Boxed);
        reached[0] = queued[0] = true;
        work.push_back(_first);
        auto merge = [&](SQInteger target, const Types &out) {
            if(target < _first || target > _last + 1) return;
            SQInteger index = target - _first;
            bool changed = !reached[index];
            reached[index] = true;
            for(SQInteger n = 0; n < _slots; ++n) {
                Mask value = incoming[index][n] | out[n];
                changed |= incoming[index][n] != value;
                incoming[index][n] = value;
            }
            if(changed && !queued[index] && target <= _last) {
                queued[index] = true; work.push_back(target);
            }
        };
        for(size_t next = 0; next < work.size(); ++next) {
            SQInteger ip = work[next], index = ip - _first;
            queued[index] = false;
            const SQBytecodeFacts &f = _analysis.facts[ip];
            const SQInstruction &i = proto->_instructions[ip];
            const Types &in = incoming[index];
            Types out = in;
            for(SQInteger n = 0; n < _slots; ++n) {
                Mask definition = _definitions[index * _slots + n];
                if(definition) out[n] = f.kills.test(n) ? definition : out[n] | definition;
            }
            // A MOVE can materialize a VM reference as a typed pointer. Only
            // deferred copies should inherit the source's semantic scalar tag.
            auto copy = [&](SQInteger dst, Mask src) {
                if(out[dst] == Boxed && !(src & ~(Int | Float | Bool))) out[dst] = src;
            };
            if(i.op == _OP_MOVE || i.op == _OP_DMOVE) copy(i._arg0, in[i._arg1]);
            if(i.op == _OP_DMOVE)
                copy(i._arg2, i._arg3 == i._arg0 ? out[i._arg0] : in[i._arg3]);
            if(f.fallthrough) merge(ip + 1, out);
            // Region exits share one epilogue. A taken branch may skip
            // intervening bytecodes between the backedge and the VM resume IP.
            if(f.target >= 0) merge(f.target == exit_ip ? _last + 1 : f.target, out);
        }
        for(SQInteger index = 0; index <= count; ++index) {
            if(!reached[index]) continue;
            for(SQInteger n = 0; n < _slots; ++n) {
                Mask t = incoming[index][n];
                const bool at_exit = index == count && exit_ip >= 0;
                if((t & (t - 1)) != 0 && (at_exit ? published.test(n) :
                    _analysis.live_in[_first + index].test(n))) return false;
            }
        }
        return true;
    }
};
#endif
