// Lower branches and nested loops over linked instances and integer-keyed
// tables. Infer field and slot types to a fixed point before emitting code.
// A failed check may restart a trip only before its first heap mutation.
#include "sqjit_intrinsics.h"
#include "sqmembercache.h"
#include <algorithm>
#include <bitset>
#include <memory>
#include <deque>
#include <functional>
#include <map>
#include <set>

namespace {

// The graph body borrows the current frame. A debug hook, open outer or
// pending write log would make intermediate state observable to the VM.
static bool graph_frame_matches(SQFunctionProto *root, SQClosure *closure, SQObjectPtr *stack,
                                SQJitContext &ctx, SQVM *vm)
{
    if(!vm || !vm->ci || ctx.active_logs || vm->_debughook || vm->_sharedstate != root->_sharedstate ||
       sq_type(vm->ci->_closure) != OT_CLOSURE || _closure(vm->ci->_closure) != closure ||
       vm->_stackbase < 0 || stack != vm->_stack._vals + vm->_stackbase ||
       vm->_top - vm->_stackbase != root->_stacksize ||
       (vm->_openouters && vm->_openouters->_valptr >= stack))
        return false;
    return true;
}

struct GraphLoop {
    enum {
        MaxUnits = 16,
        MaxDepth = 8,
        MaxTotalInsns = 1024,
        MaxFrameSlots = 256,
        MaxNodes = 4096,
        MaxLinks = 16384,
        MaxScanSlots = 65536,
        MaxCarry = 16
    };

    enum GKind : uint8_t {
        GT_UNKNOWN = 0,
        GT_INT,
        GT_FLOAT,
        GT_ARRAY,
        GT_TOFLOAT,
        GT_LENGTH,
        GT_BOOL,
        GT_NULL,
        GT_INST,
        GT_TABLE,
        GT_CLOSURE,
        GT_CLASS,
        GT_KEY,
        GT_BORROWED,
        GT_CONFLICT
    };

    enum ErrKind : uint8_t {
        ERR_NONE = 0,
        ERR_NULL_GET,
        ERR_NULL_SET,
        ERR_INT_KEY
    };

    struct ErrSite {
        ErrKind kind;
        SQString *keyStr; // Held alive via proto literal / witnesses
    };

    struct GType {
        GKind kind = GT_UNKNOWN;
        GKind element = GT_UNKNOWN; // Every element of a guarded array has this kind.
        bool nullable = false;
        SQClass *cls = nullptr;      // For GT_INST (instance class), GT_TABLE (value class), GT_CLASS
        SQClosure *cl = nullptr;     // For GT_CLOSURE
        SQString *key = nullptr;     // For GT_KEY
        int borrowedSlot = -1;       // For GT_BORROWED
        bool operator==(const GType &o) const {
            return kind == o.kind && element == o.element && nullable == o.nullable && cls == o.cls &&
                   cl == o.cl && key == o.key && borrowedSlot == o.borrowedSlot;
        }
        bool operator!=(const GType &o) const { return !(*this == o); }
        bool numeric() const { return kind == GT_INT || kind == GT_FLOAT; }
        bool isScalarVal() const { return numeric() || kind == GT_BOOL; }
        bool container() const { return kind == GT_TABLE || kind == GT_ARRAY; }
        bool isPtrVal() const { return kind == GT_INST || kind == GT_NULL; }
    };

    static GType makeFloat() { GType t; t.kind = GT_FLOAT; return t; }
    static GType makeInt() { GType t; t.kind = GT_INT; return t; }
    static GType makeBool() { GType t; t.kind = GT_BOOL; return t; }
    static GType makeNull() { GType t; t.kind = GT_NULL; t.nullable = true; return t; }
    static GType makeInst(SQClass *c, bool nullOk) { GType t; t.kind = GT_INST; t.cls = c; t.nullable = nullOk; return t; }
    static GType makeTable(SQClass *vc) { GType t; t.kind = GT_TABLE; t.cls = vc; return t; }
    static GType makeClosure(SQClosure *c) { GType t; t.kind = GT_CLOSURE; t.cl = c; return t; }
    static GType makeClass(SQClass *c) { GType t; t.kind = GT_CLASS; t.cls = c; return t; }
    static GType makeKey(SQString *s) { GType t; t.kind = GT_KEY; t.key = s; return t; }
    static GType makeBorrowed(int sl) { GType t; t.kind = GT_BORROWED; t.borrowedSlot = sl; return t; }
    static GType makeConflict() { GType t; t.kind = GT_CONFLICT; return t; }

    static GType joinType(const GType &a, const GType &b) {
        if(a.kind == GT_UNKNOWN) return b;
        if(b.kind == GT_UNKNOWN) return a;
        if(a.kind == GT_CONFLICT || b.kind == GT_CONFLICT) return makeConflict();
        if(a == b) return a;
        if(a.kind == GT_NULL && b.kind == GT_INST) return makeInst(b.cls, true);
        if(a.kind == GT_INST && b.kind == GT_NULL) return makeInst(a.cls, true);
        if(a.kind == GT_INST && b.kind == GT_INST && a.cls == b.cls)
            return makeInst(a.cls, a.nullable || b.nullable);
        if(a.kind == GT_TABLE && b.kind == GT_TABLE) {
            if(!a.cls) return b;
            if(!b.cls) return a;
            if(a.cls == b.cls) return a;
        }
        return makeConflict();
    }

    struct FieldSchema {
        GType type;
        bool read = false;
        bool written = false;
    };
    struct ClassSchema {
        SQClass *cls = nullptr;
        std::map<int, FieldSchema> fields;
        std::vector<SQObjectType> defaultTags;
        bool allocated = false;
    };
    struct GlobalRef {
        SQClosure *closure;
        SQWeakRef *root;
        SQObjectPtr key;
        SQInteger hint;
        SQClass *cls;
        SQClosure *fn;
        SQClass *shadowCls; // Receiver class whose _members must remain absent for key
    };
    struct CtorRef {
        SQClass *cls;
        SQInteger idx;      // Expected _constructoridx (-1 if no constructor)
        SQClosure *fn;      // Expected constructor closure (nullptr if idx < 0)
    };
    struct ClosureGuard {
        int slot;
        SQClosure *fn;
    };
    struct MethodRef {
        SQClass *cls;
        int index;
        SQClosure *fn;
    };
    struct CacheRef {
        SQMemberCache *site;
        SQClass *cls;
        int kind, index;
    };
    struct RootSource {
        int slot;
        SQClass *cls;
    };
    struct NullCmp {
        int slot;
        int fieldObj;
        int fieldIdx;
        bool isEq; // True for equality with null.
    };
    struct Unit {
        SQFunctionProto *proto = nullptr;
        SQClosure *closure = nullptr;
        SQBytecodeAnalysis analysis;
        int first = 0, last = 0;
        int baseSlot = 0;     // Scalar/borrowed offset in unified GraphLoop frame
        int instBaseSlot = 0; // Dedicated owned GT_INST offset (used when ownedMode)
        int depth = 0;
        std::vector<GType> entryArgs;
        std::vector<bool> argProvenNonNull;
        std::vector<std::vector<GType>> inState;
        std::vector<bool> reachable;
        std::map<int, int> callUnit;   // pc -> child unit index
        std::map<int, int> ctorUnit;   // pc -> constructor unit index (or -1)
        std::map<int, SQClass *> ctorClass;
        GType retType;
        bool hasReturn = false;
        bool isCtor = false;
        bool mayMutate = false;
    };
    struct OuterOutput {
        int slot; // -1 for temp_reg
        GKind kind;
        int frameSlot;
    };
    struct ExecCtx {
        SQInteger savedCounter = 0;
        SQInteger savedCarry[MaxCarry] = {};
        SQInteger errKey = 0;
        SQInteger cachedVal = 0;
        uint8_t didMutate = 0;
    };

    SQFunctionProto *root;
    int header, exit, extent;
    int clearThrough = -1;
    int counterSlot = -1, boundSlot = -1;
    int callbackSlot = -1;
    SQClosure *callbackClosure = nullptr;
    int totalFrameSlots = 0;
    int totalInsns = 0;
    int bodyBytes = 0;
    int reuseCount = 0;
    bool hasPtrWrites = false;
    bool hasTableOps = false;
    bool hasTableWrites = false;
    bool hasAlloc = false;
    bool hasSideExit = false;
    bool hasCalls = false;
    bool usesTempReg = false;
    bool allocatedNeedEpoch = false;
    SQUnsignedInteger allocatedClassEpoch = 0;

    std::deque<Unit> units;
    std::map<SQClass *, ClassSchema> schemas;
    std::vector<RootSource> rootSources;
    std::vector<ClosureGuard> liveClosures;
    std::vector<MethodRef> methods;
    std::vector<CtorRef> ctors;
    std::vector<CacheRef> caches;
    std::vector<GlobalRef> globals;
    std::vector<std::pair<int, SQWeakRef *>> borrowedRoots;
    std::set<SQString *> absentKeys;
    std::set<SQString *> absentArrayKeys;
    SQObjectPtr *sampleStack = nullptr;
    std::vector<SQObjectPtr> witnesses;
#if SQJIT_HAS_EXTERNAL_NATIVE
    SQSlotSet positiveDivisors;
    SQSlotSet indexDivisors, powerOfTwoDivisors;
    std::bitset<MaxTotalInsns> cyclicReads;
    bool ascendingCounter = false;
#endif
    std::vector<int> carrySlots; // Integer or double, excluding counter and bound.
    std::vector<int> arrayRoots;
    SQObjectPtr conversionKey;
    bool usesLength = false;
    bool usesArrays = false;
    SQInteger sampledMinimum = 0;
    SQInteger requiredLength = 0;

    static SQInteger floatBits(SQFloat value) {
        SQInteger bits = 0;
        memcpy(&bits, &value, std::min(sizeof(bits), sizeof(value)));
        return bits;
    }

    void publish(SQObjectPtr *stack, int slot, SQInteger bits) const {
        if(units[0].entryArgs[slot].kind == GT_FLOAT) {
            SQFloat value = 0;
            memcpy(&value, &bits, std::min(sizeof(bits), sizeof(value)));
            stack[slot] = value;
        } else {
            stack[slot] = bits;
        }
    }
    std::vector<int> allOwnedInstSlots; // Active owned GT_INST frame slots (cleaned on side-exit/error)
    std::vector<ErrSite> errSites;
    std::vector<OuterOutput> outputs;
    struct Link {
        const SQObjectPtr *field;
        SQInstance *before;
    };
    std::vector<Link> links;
    // A closed set of plain instances can be rearranged with no calls into
    // the VM. The original edge counts keep every borrowed pointer alive
    // until we reconcile the final graph, including on an exceptional exit.
    bool batchLinks() const { return hasPtrWrites && !hasAlloc && !hasTableOps; }
    void publishLinks() {
        for(auto &link : links) {
            auto *after = sq_type(*link.field) == OT_INSTANCE ? _instance(*link.field) : nullptr;
            if(after == link.before) link.before = nullptr;
            else if(after) __ObjAddRef(after);
        }
        // Releasing one owner may destroy other instances. All field
        // reads and increments must be finished before the first release.
        for(auto &link : links) __ObjRelease(link.before);
        links.clear();
    }
    std::vector<SQInteger> frame;
    SQJitCode body;
    bool reportedCallback = false;

    GraphLoop(SQFunctionProto *p, int h, int e)
        : root(p), header(h), exit(e), extent(p->_stacksize) {}
    SQClosure *callbackTarget() const { return callbackSlot >= 0 ? callbackClosure : nullptr; }
    std::vector<int> callbackSlots() const {
        std::vector<int> out;
        out.reserve(liveClosures.size());
        for(const auto &cg : liveClosures) out.push_back(cg.slot);
        return out;
    }

    void addWitness(SQRefCounted *x, SQObjectType kind) {
        sqjit_keep_weak_reference(witnesses, x->GetWeakRef(kind));
    }

    bool isRootSlot(int sl) const {
        for(const auto &rs : rootSources)
            if(rs.slot == sl) return true;
        return false;
    }

    bool observeSampleField(SQClass *cls, int fieldIdx, const SQObject &val) {
        auto &sch = schemas[cls];
        sch.cls = cls;
        auto &fs = sch.fields[fieldIdx];
        GType obs;
        switch(sq_type(val)) {
        case OT_INTEGER: obs = makeInt(); break;
        case OT_FLOAT: obs = makeFloat(); break;
        case OT_NULL:
            if(_rawval(val) != 0) return false;
            obs = makeNull();
            break;
        case OT_INSTANCE: {
            SQClass *fc = _instance(val)->_class;
            if(!fc || !fc->_locked) return false;
            addWitness(fc, OT_CLASS);
            schemas[fc].cls = fc;
            obs = makeInst(fc, true);
            break;
        }
        case OT_TABLE: {
            SQTable *tbl = _table(val);
            if(tbl->_delegate || tbl->_weakref || tbl->_jit_epoch_guard) return false;
            SQClass *valCls = nullptr;
            for(int m = 0; m < tbl->Capacity(); ++m) {
                const SQObjectPtr *k = nullptr, *v = nullptr;
                if(!tbl->RawSlotAt(m, &k, &v)) continue;
                if(sq_type(*k) != OT_INTEGER || sq_type(*v) != OT_INSTANCE) return false;
                SQClass *vc = _instance(*v)->_class;
                if(!vc || !vc->_locked) return false;
                if(valCls && valCls != vc) return false;
                valCls = vc;
            }
            if(valCls) {
                addWitness(valCls, OT_CLASS);
                schemas[valCls].cls = valCls;
            }
            obs = makeTable(valCls);
            break;
        }
        default: return false;
        }
        GType joined = joinType(fs.type, obs);
        if(joined.kind == GT_CONFLICT) return false;
        fs.type = joined;
        return true;
    }

    // Bound both object count and work on sparse tables. Charge shared
    // objects only once, across all of the loop's live-in roots.
    struct Traversal {
        std::vector<SQInstance *> pending;
        std::set<SQInstance *> visited;
        size_t remaining = MaxScanSlots;
        SQInteger shortestArray = MaxScanSlots;

        bool enqueue(SQInstance *obj) {
            if(visited.insert(obj).second) {
                if(visited.size() > MaxNodes) return false;
                pending.push_back(obj);
            }
            return true;
        }

        bool charge(size_t slots) {
            if(slots > remaining) return false;
            remaining -= slots;
            return true;
        }

        SQInstance *pop() {
            auto *obj = pending.back();
            pending.pop_back();
            return obj;
        }
    };

    // Array elements are borrowed for one native entry. Only reads are
    // supported, so checking every tag and class here suffices even when
    // different indexes refer to the same instance.
    static bool scanArray(Traversal &scan, SQArray *array, GType &type) {
        const auto size = array->_values.size();
        if(!size || !scan.charge(size)) return false;
        scan.shortestArray = std::min(scan.shortestArray, (SQInteger)size);
        GType observed;
        observed.kind = GT_ARRAY;
        for(SQUnsignedInteger i = 0; i < size; ++i) {
            const auto &value = array->_values[i];
            GKind element;
            if(sq_type(value) == OT_FLOAT) element = GT_FLOAT;
            else if(sq_type(value) == OT_INTEGER) element = GT_INT;
            else if(sq_type(value) == OT_INSTANCE) {
                element = GT_INST;
                SQInstance *obj = _instance(value);
                if(!scan.enqueue(obj) || (i && obj->_class != observed.cls)) return false;
                observed.cls = obj->_class;
            } else return false;
            if(i && observed.element != element) return false;
            observed.element = element;
        }
        if(type.kind == GT_UNKNOWN) type = observed;
        return type == observed;
    }

    bool seedFromSample(Unit &unit) {
        Traversal scan;
        for(int slot : arrayRoots) {
            if(!scanArray(scan, _array(sampleStack[slot]), unit.entryArgs[slot])) return false;
            usesArrays = true;
        }
        for(const auto &rs : rootSources)
            if(!scan.enqueue(_instance(sampleStack[rs.slot]))) return false;
        while(!scan.pending.empty()) {
            SQInstance *cur = scan.pop();
            SQClass *cls = cur->_class;
            if(!cls || !cls->_locked || !scan.charge(cls->_defaultvalues.size())) return false;
            addWitness(cls, OT_CLASS);
            schemas[cls].cls = cls;
            for(int f = 0; f < (int)cls->_defaultvalues.size(); ++f) {
                const SQObjectPtr &v = cur->_values[f];
                if(sq_type(v) == OT_ARRAY) {
                    if(!scanArray(scan, _array(v), schemas[cls].fields[f].type)) return false;
                    usesArrays = true;
                    continue;
                }
                if(sq_type(v) == OT_INSTANCE) {
                    if(!scan.enqueue(_instance(v))) return false;
                } else if(sq_type(v) == OT_TABLE) {
                    SQTable *tbl = _table(v);
                    if(!scan.charge(tbl->Capacity())) return false;
                    for(int m = 0; m < tbl->Capacity(); ++m) {
                        const SQObjectPtr *k = nullptr, *tv = nullptr;
                        if(!tbl->RawSlotAt(m, &k, &tv)) continue;
                        if(sq_type(*tv) != OT_INSTANCE || !scan.enqueue(_instance(*tv))) return false;
                    }
                }
                if(!observeSampleField(cls, f, v)) return false;
            }
        }
        sampledMinimum = scan.shortestArray;
        return true;
    }

    // Only a definition in the same basic block can establish a range.
    // Stop at the first write even when an older mask would be convenient.
    static SQInteger indexLimit(const Unit &u, int pc) {
        const auto *code = u.proto->_instructions;
        const auto &get = code[pc];
        if(get.op == _OP_GETK) return _integer(u.proto->_literals[get._arg1]);
        auto definition = [&](int pos, int slot) {
            while(pos > u.first && !u.analysis.leaders[pos]) {
                --pos;
                if(u.analysis.facts[pos].writes.test(slot)) return pos;
            }
            return -1;
        };
        auto constant = [&](int pos) -> SQInteger {
            if(pos < 0) return -1;
            const auto &load = code[pos];
            if(load.op == _OP_LOADINT) return load._arg1;
            if(load.op == _OP_LOAD && sq_type(u.proto->_literals[load._arg1]) == OT_INTEGER)
                return _integer(u.proto->_literals[load._arg1]);
            return -1;
        };
        int pos = definition(pc, get._arg2);
        if(pos < 0) return -1;
        const auto &write = code[pos];
        if(write.op != _OP_BITW || write._arg3 != BW_AND) return constant(pos);
        SQInteger mask = constant(definition(pos, write._arg1));
        return mask >= 0 ? mask : constant(definition(pos, write._arg2));
    }

#if SQJIT_HAS_EXTERNAL_NATIVE
    // For array[i % width], the width can change between entries. Guard
    // it against the shortest reachable array, without baking in a size.
    bool guardCyclicIndex(const Unit &u, int pc) {
        if(!ascendingCounter || &u != &units.front() || pc == u.first || u.analysis.leaders[pc])
            return false;
        const auto &get = root->_instructions[pc];
        const auto &mod = root->_instructions[pc-1];
        if(get.op != _OP_GET || mod.op != _OP_MOD || mod._arg0 != get._arg2 ||
           mod._arg2 != counterSlot || u.analysis.loop_written[header].test(mod._arg1) ||
           std::find(carrySlots.begin(), carrySlots.end(), mod._arg1) == carrySlots.end() ||
           sq_type(sampleStack[mod._arg1]) != OT_INTEGER) return false;
        const auto width = _integer(sampleStack[mod._arg1]);
        if(width <= 0 || width > sampledMinimum) return false;
        cyclicReads.set(pc);
        positiveDivisors.set(mod._arg1);
        indexDivisors.set(mod._arg1);
        if((width & (width - 1)) == 0) powerOfTwoDivisors.set(mod._arg1);
        return true;
    }
#endif

    // Seed the field types of a newly allocated class from its defaults.
    // If the class is not yet locked (first iteration before first instantiation),
    // record _jit_class_epoch and require cls->_locked && _all_scalar_defaults in prepare().
    bool seedFromClassDefaults(SQClass *cls) {
        if(!cls || cls->_udsize || cls->_hook || cls->_defaultvalues.size() > MaxScanSlots) return false;
        if(cls->_locked && !cls->_all_scalar_defaults) return false;
        int nf = (int)cls->_defaultvalues.size();
        for(int f = 0; f < nf; ++f) {
            if(ISREFCOUNTED(sq_type(cls->_defaultvalues[f].val))) return false;
        }
        if(!cls->_locked) {
            if(!allocatedNeedEpoch) {
                allocatedNeedEpoch = true;
                allocatedClassEpoch = root->_sharedstate->_jit_class_epoch;
            }
            cls->_jit_tracked = true;
        }
        addWitness(cls, OT_CLASS);
        auto &sch = schemas[cls];
        sch.cls = cls;
        sch.allocated = true;
        sch.defaultTags.resize(nf);
        for(int f = 0; f < nf; ++f) {
            const auto &value = cls->_defaultvalues[f].val;
            sch.defaultTags[f] = sq_type(value);
            if(!observeSampleField(cls, f, value)) return false;
        }
        return true;
    }

    // Record a schema update when a field is written or read during dataflow.
    bool recordFieldUse(SQClass *cls, int fieldIdx, bool isWrite, const GType &valType, bool &schemaChanged) {
        auto &sch = schemas[cls];
        sch.cls = cls;
        auto &fs = sch.fields[fieldIdx];
        if(isWrite) {
            fs.written = true;
            GType wt = valType;
            if(wt.kind == GT_INST) wt.nullable = true; // Allow null or inst in pointer fields
            GType joined = joinType(fs.type, wt);
            if(joined.kind == GT_CONFLICT) return false;
            if(joined != fs.type) {
                fs.type = joined;
                schemaChanged = true;
            }
            if(joined.kind == GT_INST || joined.kind == GT_NULL) hasPtrWrites = true;
        } else {
            fs.read = true;
        }
        return true;
    }

    // Resolve class member or root-table global class lookup.
    bool resolveMember(SQClosure *callerCl, int pc, SQFunctionProto *p, bool isCached,
                       const GType &self, SQString *keyStr, bool isReceiverZero,
                       bool isStore, const GType &storeVal, GType &outType,
                       int &outFieldIdx, bool &schemaChanged) {
        outFieldIdx = -1;
        SQObjectPtr keyObj(keyStr);
        // A string lookup on an array checks its default delegate before
        // consulting the function's root. The elements cannot shadow it.
        const bool arrayReceiver = self.borrowedSlot == 0 && sampleStack && sq_type(sampleStack[0]) == OT_ARRAY;
        if(!isStore && isReceiverZero && self.kind == GT_BORROWED && sampleStack &&
           self.borrowedSlot >= 0 && self.borrowedSlot < root->_stacksize &&
           callerCl && callerCl->_root && sq_type(callerCl->_root->_obj) == OT_TABLE &&
           (arrayReceiver || (sq_type(sampleStack[self.borrowedSlot]) == OT_TABLE &&
            _table(sampleStack[self.borrowedSlot]) == _table(callerCl->_root->_obj)))) {
            if(arrayReceiver) {
                if(_table(root->_sharedstate->_array_default_delegate)->GetRawSlot(keyObj)) return false;
                absentArrayKeys.insert(keyStr);
            } else {
                bool seenB = false;
                for(const auto &br : borrowedRoots)
                    if(br.first == self.borrowedSlot && br.second == callerCl->_root) { seenB = true; break; }
                if(!seenB) borrowedRoots.push_back({self.borrowedSlot, callerCl->_root});
            }
            SQObjectPtr *gval = _table(callerCl->_root->_obj)->GetRawSlot(keyObj);
            if(!gval) return false;
            if(sq_type(*gval) == OT_CLASS) {
                SQClass *gcls = _class(*gval);
                if(!seedFromClassDefaults(gcls)) return false;
                addWitness(callerCl->_root, OT_WEAKREF);
                bool seenG = false;
                for(const auto &gr : globals)
                    if(gr.closure == callerCl && _string(gr.key) == keyStr) { seenG = true; break; }
                if(!seenG) globals.push_back({callerCl, callerCl->_root, keyObj, -1, gcls, nullptr, nullptr});
                outType = makeClass(gcls);
                return true;
            }
            if(sq_type(*gval) == OT_CLOSURE) {
                SQClosure *gcl = _closure(*gval);
                if(!gcl || gcl->_env || !gcl->_function) return false;
                addWitness(callerCl->_root, OT_WEAKREF);
                addWitness(gcl, OT_CLOSURE);
                bool seenG = false;
                for(const auto &gr : globals)
                    if(gr.closure == callerCl && _string(gr.key) == keyStr) { seenG = true; break; }
                if(!seenG) globals.push_back({callerCl, callerCl->_root, keyObj, -1, nullptr, gcl, nullptr});
                outType = makeClosure(gcl);
                return true;
            }
            return false;
        }
        if(self.kind != GT_INST || !self.cls) return false;
        SQClass *cls = self.cls;
        if(!cls->_locked && (!schemas.count(cls) || !schemas[cls].allocated)) return false;
        const SQObjectPtr *m = cls->_members->GetRawSlot(keyObj);
        if(m && sq_type(*m) == OT_INTEGER) {
            int idx = (int)_member_idx(*m);
            if(isCached) {
                if(SQMemberCache *site = p->MemberCacheAt(pc)) {
                    bool dup = false;
                    for(const auto &c : caches) {
                        if(c.site == site) {
                            if(c.cls != cls) return false;
                            dup = true;
                            break;
                        }
                    }
                    if(!dup)
                        caches.push_back({site, cls,
                                          _ismethod(*m) ? SQ_MEMBER_CACHE_INSTANCE_METHOD
                                                        : SQ_MEMBER_CACHE_INSTANCE_FIELD,
                                          idx});
                }
            }
            if(_ismethod(*m)) {
                if(isStore || idx >= (int)cls->_methods.size()) return false;
                const SQObjectPtr &fn = cls->_methods[idx].val;
                if(sq_type(fn) != OT_CLOSURE) return false;
                SQClosure *mcl = _closure(fn);
                if(!mcl || mcl->_env || !mcl->_function) return false;
                addWitness(mcl, OT_CLOSURE);
                bool found = false;
                for(const auto &mr : methods)
                    if(mr.cls == cls && mr.index == idx && mr.fn == mcl) { found = true; break; }
                if(!found) methods.push_back({cls, idx, mcl});
                outType = makeClosure(mcl);
                return true;
            }
            if(!_isfield(*m) || idx >= (int)cls->_defaultvalues.size()) return false;
            outFieldIdx = idx;
            if(isStore) {
                if(!recordFieldUse(cls, idx, true, storeVal, schemaChanged)) return false;
                outType = storeVal;
                return true;
            }
            auto &sch = schemas[cls];
            sch.cls = cls;
            auto &fs = sch.fields[idx];
            fs.read = true;
            if(fs.type.kind == GT_UNKNOWN) {
                if(!observeSampleField(cls, idx, cls->_defaultvalues[idx].val)) return false;
                schemaChanged = true;
            }
            outType = fs.type;
            return outType.kind != GT_UNKNOWN && outType.kind != GT_CONFLICT;
        }
        // Fall back to a global class only when the receiver cannot supply the key.
        if(isStore || !isReceiverZero || !callerCl || !callerCl->_root ||
           sq_type(callerCl->_root->_obj) != OT_TABLE || !cls->MtGetIgnoresString())
            return false;
        SQSharedState *ss = root->_sharedstate;
        if(_table(ss->_instance_default_delegate)->GetRawSlot(keyObj)) return false;
        SQObjectPtr *gval = _table(callerCl->_root->_obj)->GetRawSlot(keyObj);
        if(!gval || sq_type(*gval) != OT_CLASS) return false;
        SQClass *gcls = _class(*gval);
        if(!seedFromClassDefaults(gcls)) return false;
        addWitness(callerCl->_root, OT_WEAKREF);
        // Already locked constructors do not require an epoch check.
        // A new instance delegate entry can still shadow the global.
        absentKeys.insert(keyStr);
        bool seen = false;
        for(const auto &gr : globals)
            if(gr.closure == callerCl && _string(gr.key) == keyStr) { seen = true; break; }
        if(!seen) globals.push_back({callerCl, callerCl->_root, keyObj, -1, gcls, nullptr, cls});
        outType = makeClass(gcls);
        return true;
    }

    int getOrCreateUnit(SQClosure *cl, const std::vector<GType> &args, int depth, bool isCtor) {
        if(!cl || cl->_env || !cl->_function || depth > MaxDepth) return -1;
        SQFunctionProto *p = cl->_function;
        if(p->_sharedstate != root->_sharedstate || p->_bgenerator || p->_varparams ||
           p->_nparameters != (SQInteger)args.size() || p->_stacksize < p->_nparameters ||
           p->_stacksize > MAX_FUNC_STACKSIZE || p->_ninstructions <= 0 || p->_ninstructions > 256)
            return -1;
        for(size_t u = 0; u < units.size(); ++u) {
            if(units[u].proto == p && units[u].closure == cl && units[u].entryArgs == args &&
               units[u].isCtor == isCtor)
                return (int)u;
        }
        if((int)units.size() >= MaxUnits || totalInsns + p->_ninstructions > MaxTotalInsns ||
           totalFrameSlots + p->_stacksize > MaxFrameSlots)
            return -1;
        SQBytecodeAnalysis an;
        if(!an.Build(p->_instructions, p->_ninstructions, p->_stacksize)) return -1;
        addWitness(cl, OT_CLOSURE);
        Unit u;
        u.proto = p;
        u.closure = cl;
        u.analysis = std::move(an);
        u.first = 0;
        u.last = (int)p->_ninstructions;
        u.baseSlot = totalFrameSlots;
        u.instBaseSlot = totalFrameSlots;
        u.depth = depth;
        u.entryArgs = args;
        u.isCtor = isCtor;
        totalFrameSlots += (int)p->_stacksize;
        totalInsns += (int)p->_ninstructions;
        units.push_back(std::move(u));
        return (int)units.size() - 1;
    }

    bool analyzeUnit(int uid, bool &schemaChanged, std::set<SQFunctionProto *> &activeStack) {
        Unit &u = units[uid];
        SQFunctionProto *p = u.proto;
        if(!activeStack.insert(p).second) return false; // Disallow recursion
        const int nins = (int)p->_ninstructions;
        const int nslots = (int)p->_stacksize;
        u.inState.assign(nins + 1, std::vector<GType>(nslots));
        u.reachable.assign(nins + 1, false);
        u.retType = GType();
        u.hasReturn = false;
        u.mayMutate = false;
        u.argProvenNonNull.assign(u.entryArgs.size(), true);
        // An overwritten parameter no longer describes the argument the
        // caller passed. A tail call can also bypass every explicit return.
        if(uid != 0) {
            for(int pc = u.first; pc < u.last; ++pc) {
                for(size_t k = 0; k < u.entryArgs.size(); ++k)
                    if(u.analysis.facts[pc].writes.test(k) || p->_instructions[pc].op == _OP_TAILCALL)
                        u.argProvenNonNull[k] = false;
            }
        }
        std::vector<std::map<int, NullCmp>> inNullCmp(nins + 1);
        std::vector<std::map<int, bool>> inConstBool(nins + 1);
        std::vector<std::map<int, std::pair<int, int>>> inFieldSrc(nins + 1);
        std::vector<std::set<std::pair<int, int>>> inNonNullField(nins + 1);
        std::vector<std::map<int, int>> inCopyAlias(nins + 1);

        u.reachable[u.first] = true;
        for(size_t i = 0; i < u.entryArgs.size() && (int)i < nslots; ++i) u.inState[u.first][i] = u.entryArgs[i];

        std::vector<int> worklist;
        std::vector<bool> inQueue(nins + 1, false);
        auto enqueue = [&](int target, const std::vector<GType> &st,
                           const std::map<int, NullCmp> &nc,
                           const std::map<int, bool> &cb,
                           const std::map<int, std::pair<int, int>> &fsrc,
                           const std::set<std::pair<int, int>> &nnf,
                           const std::map<int, int> &calias) -> bool {
            if(target < u.first || target > u.last) return false;
            bool changed = false;
            const bool filterLive = (target < nins);
            auto keepSlot = [&](int k) {
                return !filterLive || u.analysis.live_in[target].test(k) ||
                       (uid == 0 && u.entryArgs[k].numeric()) ||
                       (uid > 0 && k < (int)u.entryArgs.size() && u.entryArgs[k].kind == GT_INST);
            };
            if(!u.reachable[target]) {
                u.reachable[target] = true;
                u.inState[target].assign(nslots, GType());
                for(int k = 0; k < nslots; ++k)
                    if(keepSlot(k)) u.inState[target][k] = st[k];
                inNullCmp[target] = nc;
                inConstBool[target] = cb;
                inFieldSrc[target] = fsrc;
                inNonNullField[target] = nnf;
                inCopyAlias[target] = calias;
                changed = true;
            } else {
                for(int k = 0; k < nslots; ++k) {
                    if(!keepSlot(k)) continue;
                    GType j = joinType(u.inState[target][k], st[k]);
                    if(j.kind == GT_CONFLICT) return false;
                    if(j != u.inState[target][k]) {
                        u.inState[target][k] = j;
                        changed = true;
                    }
                }
                // A discarded proof can make a later dereference nullable,
                // even when the types at this join did not change. Propagate
                // losses through paths already visited by the worklist.
                for(auto it = inNullCmp[target].begin(); it != inNullCmp[target].end();) {
                    auto f = nc.find(it->first);
                    if(f == nc.end() || f->second.slot != it->second.slot ||
                       f->second.fieldObj != it->second.fieldObj ||
                       f->second.fieldIdx != it->second.fieldIdx ||
                       f->second.isEq != it->second.isEq) {
                        it = inNullCmp[target].erase(it);
                        changed = true;
                    } else
                        ++it;
                }
                for(auto it = inConstBool[target].begin(); it != inConstBool[target].end();) {
                    auto f = cb.find(it->first);
                    if(f == cb.end() || f->second != it->second) {
                        it = inConstBool[target].erase(it);
                        changed = true;
                    } else
                        ++it;
                }
                for(auto it = inFieldSrc[target].begin(); it != inFieldSrc[target].end();) {
                    auto f = fsrc.find(it->first);
                    if(f == fsrc.end() || f->second != it->second) {
                        it = inFieldSrc[target].erase(it);
                        changed = true;
                    } else
                        ++it;
                }
                for(auto it = inNonNullField[target].begin(); it != inNonNullField[target].end();) {
                    if(!nnf.count(*it)) {
                        it = inNonNullField[target].erase(it);
                        changed = true;
                    } else
                        ++it;
                }
                for(auto it = inCopyAlias[target].begin(); it != inCopyAlias[target].end();) {
                    auto f = calias.find(it->first);
                    if(f == calias.end() || f->second != it->second) {
                        it = inCopyAlias[target].erase(it);
                        changed = true;
                    } else
                        ++it;
                }
            }
            if(changed && target < u.last && !inQueue[target]) {
                inQueue[target] = true;
                worklist.push_back(target);
            }
            return true;
        };

        worklist.push_back(u.first);
        inQueue[u.first] = true;

        auto literalType = [&](int idx) -> GType {
            if(idx < 0 || idx >= p->_nliterals) return makeConflict();
            const SQObjectPtr &x = p->_literals[idx];
            if(sq_type(x) == OT_INTEGER) return makeInt();
            if(sq_type(x) == OT_FLOAT) return makeFloat();
            if(sq_type(x) == OT_STRING) return makeKey(_string(x));
            if(sq_type(x) == OT_BOOL) return makeBool();
            if(sq_type(x) == OT_NULL) return makeNull();
            return makeConflict();
        };

        int iterGuard = 0;
        while(!worklist.empty()) {
            if(++iterGuard > nins * 32 + 256) {
                activeStack.erase(p);
                return false;
            }
            int pc = worklist.back();
            worklist.pop_back();
            inQueue[pc] = false;
            if(pc >= u.last) continue;

            std::vector<GType> s = u.inState[pc];
            std::map<int, NullCmp> nc = inNullCmp[pc];
            std::map<int, bool> cb = inConstBool[pc];
            std::map<int, std::pair<int, int>> fsrc = inFieldSrc[pc];
            std::set<std::pair<int, int>> nnf = inNonNullField[pc];
            std::map<int, int> calias = inCopyAlias[pc];

            auto killSlot = [&](int sl) {
                nc.erase(sl);
                cb.erase(sl);
                fsrc.erase(sl);
                calias.erase(sl);
                for(auto it = nc.begin(); it != nc.end();) {
                    if(it->second.slot == sl || it->second.fieldObj == sl) it = nc.erase(it);
                    else ++it;
                }
                for(auto it = fsrc.begin(); it != fsrc.end();) {
                    if(it->second.first == sl) it = fsrc.erase(it);
                    else ++it;
                }
                for(auto it = nnf.begin(); it != nnf.end();) {
                    if(it->first == sl) it = nnf.erase(it);
                    else ++it;
                }
                for(auto it = calias.begin(); it != calias.end();) {
                    if(it->second == sl) it = calias.erase(it);
                    else ++it;
                }
            };
            auto killField = [&](int fieldIdx) {
                for(auto it = nc.begin(); it != nc.end();) {
                    if(it->second.fieldIdx == fieldIdx) it = nc.erase(it);
                    else ++it;
                }
                for(auto it = fsrc.begin(); it != fsrc.end();) {
                    if(it->second.second == fieldIdx) it = fsrc.erase(it);
                    else ++it;
                }
                for(auto it = nnf.begin(); it != nnf.end();) {
                    if(it->second == fieldIdx) it = nnf.erase(it);
                    else ++it;
                }
            };

            const auto ins = p->_instructions[pc];
            const int op = ins.op, d = ins._arg0, a = ins._arg1, b = ins._arg2, c = ins._arg3;
            auto fail = [&]() {
                if(sqjit_context(root->_sharedstate).trace)
                    scprintf(_SC("[sqjit] graph loop reject %s at %s pc=%d op=%d d=%d a=%d(k=%d) b=%d(k=%d) c=%d\n"),
                             sqjit_diag_proto_name(root), sqjit_diag_proto_name(p), pc, op, d,
                             a, (a >= 0 && a < nslots ? (int)s[a].kind : -1),
                             b, (b >= 0 && b < nslots ? (int)s[b].kind : -1), c);
                activeStack.erase(p);
                return false;
            };

            switch(op) {
            case _OP_LINE: break;
            case _OP_LOADINT:
                killSlot(d);
                s[d] = makeInt();
                break;
            case _OP_LOADBOOL:
                killSlot(d);
                s[d] = makeBool();
                break;
            case _OP_LOADNULLS:
                for(int i = 0; i < a; ++i) { killSlot(d + i); s[d + i] = makeNull(); }
                break;
            case _OP_LOAD:
                killSlot(d);
                s[d] = literalType(a);
                if(s[d].kind == GT_CONFLICT) return fail();
                break;
            case _OP_DLOAD:
                killSlot(d);
                s[d] = literalType(a);
                killSlot(b);
                s[b] = literalType(c);
                if(s[d].kind == GT_CONFLICT || s[b].kind == GT_CONFLICT) return fail();
                break;
            case _OP_MOVE:
                killSlot(d);
                s[d] = s[a];
                if(s[d].kind == GT_UNKNOWN) return fail();
                if(d != a) calias[d] = a;
                break;
            case _OP_DMOVE:
                // The second move sees the result of the first. Lowering
                // uses the input representation for both source slots.
                if(c == d && s[c] != s[a]) return fail();
                killSlot(d);
                s[d] = s[a];
                if(d != a) calias[d] = a;
                killSlot(b);
                s[b] = s[c];
                if(b != c) calias[b] = c;
                if(s[d].kind == GT_UNKNOWN || s[b].kind == GT_UNKNOWN) return fail();
                break;
            case _OP_ADD:
            case _OP_SUB:
            case _OP_MUL:
            case _OP_DIV: {
                if(!s[b].numeric() || !s[a].numeric()) return fail();
                bool fp = s[b].kind == GT_FLOAT || s[a].kind == GT_FLOAT;
                if(op == _OP_DIV && !fp) return fail();
                killSlot(d);
                s[d] = fp ? makeFloat() : makeInt();
                break;
            }
#if SQJIT_HAS_EXTERNAL_NATIVE
            case _OP_MOD: // The ARM64 emitter must prove or guard the divisor.
#endif
            case _OP_BITW:
                if(s[b].kind != GT_INT || s[a].kind != GT_INT) return fail();
                killSlot(d);
                s[d] = makeInt();
                break;
            case _OP_NEG:
                if(!s[a].numeric()) return fail();
                killSlot(d);
                s[d] = s[a];
                break;
            case _OP_BWNOT:
                if(s[a].kind != GT_INT) return fail();
                killSlot(d);
                s[d] = makeInt();
                break;
            case _OP_INCL:
            case _OP_PINCL:
                if(s[a].kind != GT_INT) return fail();
                if(op == _OP_PINCL) {
                    if(d == a || d >= nslots) return fail();
                    killSlot(d);
                    s[d] = makeInt();
                }
                killSlot(a);
                s[a] = makeInt();
                break;
            case _OP_GET:
            case _OP_GETK:
            case _OP_PREPCALL:
            case _OP_PREPCALLK: {
                bool prep = op == _OP_PREPCALLK || op == _OP_PREPCALL;
                bool cached = op == _OP_GETK || op == _OP_PREPCALLK;
                int recvIdx = op == _OP_GET ? a : b;
                GType self = s[recvIdx];
                GType key = cached ? literalType(a) : s[op == _OP_GET ? b : a];
                if(key.kind == GT_CONFLICT) return fail();
                if(prep && key.kind == GT_KEY && (self.numeric() || self.kind == GT_ARRAY)) {
                    GType intrinsic;
                    if(self.numeric() && key.key->_len == 7 && !scstrcmp(key.key->_val, _SC("tofloat"))) {
                        conversionKey = key.key;
                        intrinsic.kind = GT_TOFLOAT;
                    } else if(self.kind == GT_ARRAY && key.key->_len == 3 && !scstrcmp(key.key->_val, _SC("len"))) {
                        usesLength = true;
                        intrinsic.kind = GT_LENGTH;
                    } else return fail();
                    killSlot(c);
                    s[c] = self;
                    killSlot(d);
                    s[d] = intrinsic;
                    usesTempReg = true;
                    break;
                }
                if(self.kind == GT_ARRAY && !prep && key.kind == GT_INT) {
                    SQInteger limit = indexLimit(u, pc);
                    if(limit >= 0 && limit < sampledMinimum) requiredLength = std::max(requiredLength, limit + 1);
#if SQJIT_HAS_EXTERNAL_NATIVE
                    else if(!guardCyclicIndex(u, pc)) hasSideExit = true;
#else
                    else hasSideExit = true;
#endif
                    killSlot(d);
                    if(self.element == GT_INST) s[d] = makeInst(self.cls, false);
                    else if(self.element == GT_FLOAT) s[d] = makeFloat();
                    else if(self.element == GT_INT) s[d] = makeInt();
                    else return fail();
                    usesTempReg = true;
                    break;
                }
                if(self.kind == GT_TABLE && !prep && key.kind == GT_INT) {
                    hasTableOps = true;
                    hasSideExit = true;
                    if(!self.cls) return fail(); // Need known value class
                    killSlot(d);
                    s[d] = makeInst(self.cls, false);
                    usesTempReg = true;
                    break;
                }
                if((self.kind != GT_INST && !(self.kind == GT_BORROWED && recvIdx == 0)) || key.kind != GT_KEY)
                    return fail();
                if(self.kind == GT_INST && self.nullable) {
                    // Slot zero falls back to the root table on a null receiver.
                    if(recvIdx == 0) return fail();
                    hasSideExit = true;
                    self.nullable = false;
                    s[recvIdx].nullable = false;
                }
                GType outT;
                int fidx = -1;
                if(!resolveMember(u.closure, pc, p, cached, self, key.key, recvIdx == 0,
                                  false, GType(), outT, fidx, schemaChanged))
                    return fail();
                if(fidx >= 0 && outT.kind == GT_INST && nnf.count({recvIdx, fidx}))
                    outT.nullable = false;
                if(prep) { killSlot(c); s[c] = self; }
                killSlot(d);
                s[d] = outT;
                if(fidx >= 0 && !prep && recvIdx != d) fsrc[d] = {recvIdx, fidx};
                usesTempReg = true;
                break;
            }
            case _OP_SET: {
                GType self = s[a], key = s[b], val = s[c];
                if(self.kind != GT_INST || key.kind != GT_KEY) return fail();
                if(!val.isScalarVal() && !val.isPtrVal()) return fail();
                if(self.nullable) {
                    hasSideExit = true;
                    self.nullable = false;
                    s[a].nullable = false;
                }
                GType outT;
                int fidx = -1;
                if(!resolveMember(u.closure, pc, p, false, self, key.key, a == 0,
                                  true, val, outT, fidx, schemaChanged))
                    return fail();
                if(fidx >= 0) killField(fidx);
                units[uid].mayMutate = true;
                if(d != 255) { killSlot(d); s[d] = val; }
                break;
            }
            case _OP_EXISTS: {
                if(s[a].kind != GT_TABLE || s[b].kind != GT_INT) return fail();
                bool emptyTbl = !s[a].cls;
                hasTableOps = true;
                killSlot(d);
                s[d] = makeBool();
                if(emptyTbl) cb[d] = false; // NEWSLOT can widen the type on the next pass.
                usesTempReg = true;
                break;
            }
            case _OP_NEWSLOT: {
                if(s[a].kind != GT_TABLE || s[b].kind != GT_INT || s[c].kind != GT_INST || s[c].nullable)
                    return fail();
                hasTableOps = true;
                hasTableWrites = true;
                if(s[a].cls && s[a].cls != s[c].cls) return fail();
                if(!s[a].cls) {
                    for(auto &kv : schemas) {
                        for(auto &fkv : kv.second.fields) {
                            if(fkv.second.type.kind == GT_TABLE && !fkv.second.type.cls) {
                                fkv.second.type.cls = s[c].cls;
                                schemaChanged = true;
                            }
                        }
                    }
                }
                units[uid].mayMutate = true;
                if(d != 255) { killSlot(d); s[d] = s[c]; }
                break;
            }
            case _OP_DELETE: {
                if(s[a].kind != GT_TABLE || s[b].kind != GT_INT) return fail();
                hasTableOps = true;
                hasTableWrites = true;
                hasSideExit = true;
                units[uid].mayMutate = true;
                if(d != 255) {
                    killSlot(d);
                    if(!s[a].cls) return fail();
                    s[d] = makeInst(s[a].cls, false);
                }
                break;
            }
            case _OP_EQ:
            case _OP_NE: {
                GType lhs = s[b];
                GType rhs = c ? literalType(a) : s[a];
                if(lhs.kind == GT_CONFLICT || rhs.kind == GT_CONFLICT) return fail();
                bool ok = (lhs.numeric() && rhs.numeric()) ||
                          (lhs.kind == GT_BOOL && rhs.kind == GT_BOOL) ||
                          (lhs.isPtrVal() && rhs.isPtrVal() &&
                           (!lhs.cls || !rhs.cls || lhs.cls == rhs.cls));
                if(!ok) return fail();
                int cmpSlot = -1, fObj = -1, fIdx = -1;
                if(lhs.kind == GT_INST && rhs.kind == GT_NULL) {
                    cmpSlot = b;
                    auto fsIt = fsrc.find(b);
                    if(fsIt != fsrc.end()) { fObj = fsIt->second.first; fIdx = fsIt->second.second; }
                } else if(lhs.kind == GT_NULL && !c && rhs.kind == GT_INST) {
                    cmpSlot = a;
                    auto fsIt = fsrc.find(a);
                    if(fsIt != fsrc.end()) { fObj = fsIt->second.first; fIdx = fsIt->second.second; }
                }
                killSlot(d);
                s[d] = makeBool();
                if(lhs.kind == GT_NULL && rhs.kind == GT_NULL) cb[d] = (op == _OP_EQ);
                else if(cmpSlot >= 0) nc[d] = {cmpSlot == d ? -1 : cmpSlot, fObj, fIdx, op == _OP_EQ};
                break;
            }
            case _OP_NOT: {
                if(!s[a].isScalarVal() && !s[a].isPtrVal()) return fail();
                auto f = nc.find(a);
                NullCmp flipped{-1, -1, -1, false};
                bool hasFlip = false;
                if(f != nc.end()) {
                    flipped = {f->second.slot, f->second.fieldObj, f->second.fieldIdx, !f->second.isEq};
                    hasFlip = true;
                }
                auto cbf = cb.find(a);
                bool hasCbFlip = (cbf != cb.end());
                bool cbVal = hasCbFlip ? !cbf->second : false;
                killSlot(d);
                s[d] = makeBool();
                if(hasFlip) nc[d] = flipped;
                if(hasCbFlip) cb[d] = cbVal;
                break;
            }
            case _OP_CMP: {
                if((c != CMP_G && c != CMP_GE && c != CMP_L && c != CMP_LE) ||
                   !s[b].numeric() || !s[a].numeric())
                    return fail();
                killSlot(d);
                s[d] = makeBool();
                break;
            }
            case _OP_JMP: {
                int target = pc + 1 + a;
                if(!enqueue(target, s, nc, cb, fsrc, nnf, calias)) return fail();
                continue;
            }
            case _OP_JCMP: {
                if((c != CMP_G && c != CMP_GE && c != CMP_L && c != CMP_LE) ||
                   !s[b].numeric() || !s[d].numeric())
                    return fail();
                int target = pc + 1 + a;
                if(!enqueue(pc + 1, s, nc, cb, fsrc, nnf, calias) ||
                   !enqueue(target, s, nc, cb, fsrc, nnf, calias))
                    return fail();
                continue;
            }
            case _OP_JZ: {
                if(!s[d].isScalarVal() && !s[d].isPtrVal()) return fail();
                int target = pc + 1 + a;
                auto cbf = cb.find(d);
                if(cbf != cb.end()) {
                    if(!enqueue(cbf->second ? (pc + 1) : target, s, nc, cb, fsrc, nnf, calias)) return fail();
                    continue;
                }
                if(s[d].kind == GT_NULL) {
                    if(!enqueue(target, s, nc, cb, fsrc, nnf, calias)) return fail();
                    continue;
                }
                std::vector<GType> sTrue = s, sFalse = s;
                std::set<std::pair<int, int>> nnfTrue = nnf, nnfFalse = nnf;
                auto f = nc.find(d);
                if(f != nc.end()) {
                    int sl = f->second.slot;
                    if(sl >= 0 && sl < nslots && s[sl].kind == GT_INST) {
                        if(f->second.isEq) {
                            sTrue[sl] = makeNull();
                            sFalse[sl] = makeInst(s[sl].cls, false);
                        } else {
                            sTrue[sl] = makeInst(s[sl].cls, false);
                            sFalse[sl] = makeNull();
                        }
                    }
                    if(f->second.fieldObj >= 0) {
                        if(f->second.isEq) nnfFalse.insert({f->second.fieldObj, f->second.fieldIdx});
                        else nnfTrue.insert({f->second.fieldObj, f->second.fieldIdx});
                    }
                } else if(s[d].kind == GT_INST) {
                    sTrue[d] = makeInst(s[d].cls, false);
                    sFalse[d] = makeNull();
                    auto fsIt = fsrc.find(d);
                    if(fsIt != fsrc.end()) nnfTrue.insert(fsIt->second);
                }
                if(!enqueue(pc + 1, sTrue, nc, cb, fsrc, nnfTrue, calias) ||
                   !enqueue(target, sFalse, nc, cb, fsrc, nnfFalse, calias))
                    return fail();
                continue;
            }
            case _OP_CALL:
            case _OP_TAILCALL: {
                if(!c || b + c > nslots) return fail();
                if(op == _OP_TAILCALL && uid == 0) return fail();
                GType callee = s[a];
                if(callee.kind == GT_TOFLOAT || callee.kind == GT_LENGTH) {
                    bool convert = callee.kind == GT_TOFLOAT;
                    if(c != 1 || (convert ? !s[b].numeric() : s[b].kind != GT_ARRAY)) return fail();
                    GType result = convert ? makeFloat() : makeInt();
                    if(op == _OP_TAILCALL) {
                        u.retType = u.hasReturn ? joinType(u.retType, result) : result;
                        u.hasReturn = true;
                        if(u.retType.kind == GT_CONFLICT) return fail();
                        continue;
                    }
                    if(d != 255) { killSlot(d); s[d] = result; }
                } else if(callee.kind == GT_CLOSURE) {
                    SQClosure *cl = callee.cl;
                    if(callbackSlot < 0 && uid == 0 && a > 0 && a < root->_nparameters &&
                       u.entryArgs[a].kind == GT_CLOSURE && u.entryArgs[a].cl == cl) {
                        callbackSlot = a;
                        callbackClosure = cl;
                    }
                    std::vector<GType> cargs(c);
                    for(int i = 0; i < c; ++i) {
                        cargs[i] = s[b + i];
                        if(cargs[i].kind == GT_UNKNOWN) return fail();
                    }
                    int cid = getOrCreateUnit(cl, cargs, u.depth + 1, false);
                    if(cid < 0) return fail();
                    if(!analyzeUnit(cid, schemaChanged, activeStack)) return fail();
                    Unit &cu = units[uid];
                    cu.callUnit[pc] = cid;
                    const Unit &childU = units[cid];
                    GType rt = childU.retType;
                    if(!childU.hasReturn) return fail();
                    for(int k = 0; k < c && k < (int)childU.argProvenNonNull.size(); ++k) {
                        if(childU.argProvenNonNull[k] && s[b + k].kind == GT_INST) {
                            s[b + k].nullable = false;
                            auto caIt = calias.find(b + k);
                            if(caIt != calias.end() && s[caIt->second].kind == GT_INST)
                                s[caIt->second].nullable = false;
                        }
                    }
                    if(childU.mayMutate) {
                        cu.mayMutate = true;
                        nc.clear();
                        fsrc.clear();
                        nnf.clear();
                    }
                    hasCalls = true;
                    if(op == _OP_TAILCALL) {
                        if(rt.kind == GT_UNKNOWN) rt = makeNull();
                        cu.retType = cu.hasReturn ? joinType(cu.retType, rt) : rt;
                        cu.hasReturn = true;
                        if(cu.retType.kind == GT_CONFLICT) return fail();
                        continue;
                    }
                    if(d != 255) {
                        killSlot(d);
                        s[d] = rt.kind == GT_UNKNOWN ? makeNull() : rt;
                    }
                } else if(callee.kind == GT_CLASS) {
                    SQClass *cls = callee.cls;
                    if(!cls || cls->_udsize || cls->_hook || (cls->_locked && !cls->_all_scalar_defaults))
                        return fail();
                    if(!schemas.count(cls) || !schemas[cls].allocated) return fail();
                    hasAlloc = true;
                    units[uid].ctorClass[pc] = cls;
                    SQObjectPtr ctor;
                    int cid = -1;
                    SQClosure *ctorCl = nullptr;
                    if(cls->GetConstructor(ctor)) {
                        if(sq_type(ctor) != OT_CLOSURE || cls->_constructoridx < 0 ||
                           cls->_constructoridx >= (SQInteger)cls->_methods.size()) return fail();
                        ctorCl = _closure(ctor);
                        addWitness(ctorCl, OT_CLOSURE);
                        std::vector<GType> cargs(c);
                        cargs[0] = makeInst(cls, false);
                        for(int i = 1; i < c; ++i) {
                            cargs[i] = s[b + i];
                            if(cargs[i].kind == GT_UNKNOWN) return fail();
                        }
                        cid = getOrCreateUnit(ctorCl, cargs, u.depth + 1, true);
                        if(cid < 0) return fail();
                        if(!analyzeUnit(cid, schemaChanged, activeStack)) return fail();
                        if(units[cid].mayMutate) {
                            units[uid].mayMutate = true;
                            nc.clear();
                            fsrc.clear();
                            nnf.clear();
                        }
                    }
                    bool seenCtor = false;
                    for(const auto &cr : ctors)
                        if(cr.cls == cls && cr.idx == cls->_constructoridx && cr.fn == ctorCl) {
                            seenCtor = true; break;
                        }
                    if(!seenCtor) ctors.push_back({cls, cls->_constructoridx, ctorCl});
                    units[uid].ctorUnit[pc] = cid;
                    if(d != 255) {
                        killSlot(d);
                        s[d] = makeInst(cls, false);
                    }
                } else {
                    return fail();
                }
                break;
            }
            case _OP_RETURN: {
                if(uid == 0) return fail();
                GType rt = d == 255 ? makeNull() : s[a];
                if(rt.kind == GT_UNKNOWN) return fail();
                Unit &cu = units[uid];
                for(size_t k = 0; k < cu.argProvenNonNull.size() && (int)k < nslots; ++k) {
                    if(s[k].kind != GT_INST || s[k].nullable) cu.argProvenNonNull[k] = false;
                }
                cu.retType = cu.hasReturn ? joinType(cu.retType, rt) : rt;
                cu.hasReturn = true;
                if(cu.retType.kind == GT_CONFLICT) return fail();
                continue;
            }
            default: return fail();
            }
            if(!enqueue(pc + 1, s, nc, cb, fsrc, nnf, calias)) return fail();
        }
        activeStack.erase(p);
        return true;
    }

    // Promote fields only when every instance access is to one live-in
    // object. A field holding a second instance (even of the same class)
    // or an array could introduce aliases. An observable exit would need
    // to flush the current values at that precise point.
    std::map<int, int> floatFieldRegisters(int next, int limit) const {
        std::map<int, int> fields;
        if(rootSources.size() != 1 || usesArrays || hasSideExit || hasPtrWrites ||
           hasTableOps || hasAlloc || schemas.size() != 1) return fields;
        for(const auto &f : schemas.begin()->second.fields) {
            const auto &info = f.second;
            if(info.read && !info.type.numeric()) return {};
            if(info.type.kind == GT_FLOAT && info.read && info.written && next < limit)
                fields.emplace(f.first, next++);
        }
        return fields;
    }

    bool lower();

    bool build(SQObjectPtr *stack, SQClosure *rootCl, const SQBytecodeAnalysis &analysis) {
        if(sizeof(SQFloat) != sizeof(SQInteger)) return false;
        if(root->_ninstructions > MaxTotalInsns || root->_stacksize > MaxFrameSlots) return false;
        const auto &test = root->_instructions[header];
        if(test.op != _OP_JCMP || test._arg3 != CMP_L || test._arg2 == test._arg0 ||
           sq_type(stack[test._arg2]) != OT_INTEGER || sq_type(stack[test._arg0]) != OT_INTEGER)
            return false;
        counterSlot = test._arg2;
        boundSlot = test._arg0;
        sampleStack = stack;

        const auto &live = analysis.live_in[header];
        Unit u0;
        u0.proto = root;
        u0.closure = rootCl;
        if(!rootCl || rootCl->_function != root) return false;
        addWitness(rootCl, OT_CLOSURE);
        u0.analysis = analysis;
        u0.first = header + 1;
        u0.last = exit - 1;
#if SQJIT_HAS_EXTERNAL_NATIVE
        // The header tests i < bound. If the only possible increment is
        // immediately before the backedge, i cannot wrap or turn negative.
        ascendingCounter = _integer(stack[counterSlot]) >= 0;
        for(int pc = u0.first; pc < u0.last; ++pc) {
            if(!analysis.facts[pc].writes.test(counterSlot)) continue;
            const auto &step = root->_instructions[pc];
            if(pc + 1 != u0.last || (step.op != _OP_INCL && step.op != _OP_PINCL) ||
               step._arg1 != counterSlot || step._arg3 != 1) ascendingCounter = false;
        }
#endif
        u0.baseSlot = 0;
        u0.depth = 0;
        u0.entryArgs.resize(root->_stacksize);
        totalFrameSlots = root->_stacksize;
        totalInsns = exit - header;

        for(int i = 0; i < root->_stacksize; ++i) {
            if(!live.test(i)) continue;
            const SQObjectPtr &v = stack[i];
            if(sq_type(v) == OT_INTEGER) {
                u0.entryArgs[i] = makeInt();
                if(i != counterSlot && i != boundSlot) carrySlots.push_back(i);
            } else if(sq_type(v) == OT_FLOAT) {
                u0.entryArgs[i] = makeFloat();
                carrySlots.push_back(i);
            } else if(sq_type(v) == OT_ARRAY) {
                // A callback read from a list can receive the list itself
                // as this. If it only looks up names, keep the receiver
                // opaque. Typed element loads still require a full scan.
                bool namesOnly = i == 0;
                for(int pc = u0.first; namesOnly && pc < u0.last; ++pc) {
                    if(!analysis.facts[pc].reads.test(i)) continue;
                    const auto &op = root->_instructions[pc];
                    namesOnly = op.op == _OP_PREPCALLK && op._arg2 == i;
                }
                if(namesOnly) {
                    u0.entryArgs[i] = makeBorrowed(i);
                    usesArrays = true;
                } else arrayRoots.push_back(i);
            } else if(sq_type(v) == OT_CLOSURE) {
                addWitness(_closure(v), OT_CLOSURE);
                u0.entryArgs[i] = makeClosure(_closure(v));
                liveClosures.push_back({i, _closure(v)});
            } else if(sq_type(v) == OT_INSTANCE) {
                SQInstance *inst = _instance(v);
                u0.entryArgs[i] = makeInst(inst->_class, false);
                rootSources.push_back({i, inst->_class});
            } else {
                u0.entryArgs[i] = makeBorrowed(i);
            }
        }
        if((rootSources.empty() && arrayRoots.empty()) || carrySlots.size() > MaxCarry ||
           !seedFromSample(u0)) return false;
        units.push_back(std::move(u0));

        // Decline compilation if the field types have not stabilized after four passes.
        for(int pass = 0; pass < 4; ++pass) {
            bool schemaChanged = false;
            std::set<SQFunctionProto *> active;
            hasPtrWrites = false;
            hasTableOps = false;
            hasTableWrites = false;
            hasAlloc = false;
            hasSideExit = false;
            requiredLength = 0;
#if SQJIT_HAS_EXTERNAL_NATIVE
            indexDivisors.reset();
            powerOfTwoDivisors.reset();
            cyclicReads.reset();
#endif
            hasCalls = false;
            usesTempReg = false;
            if(!analyzeUnit(0, schemaChanged, active)) return false;
            if(!schemaChanged) break;
            if(pass == 3) return false;
        }
        if(!hasCalls) return false;
        // An array can retain a node that is otherwise unreachable. Keep
        // borrowing separate from plans that release or create owners.
        if(usesArrays && (hasPtrWrites || hasAlloc || hasTableWrites)) return false;

        const Unit &rootU = units[0];
        if(!rootU.reachable[exit - 1]) return false;
        const auto &endSt = rootU.inState[exit - 1];
        if(endSt[counterSlot].kind != GT_INT || endSt[boundSlot].kind != GT_INT) return false;
        for(int cs : carrySlots) {
            if(endSt[cs] != rootU.entryArgs[cs]) return false;
        }
        // Keep the bound, object roots and closures invariant. Account for
        // overwritten scratch slots, including the argument windows cleared
        // by SQVM::Return.
        std::vector<bool> writtenScratch(root->_stacksize, false);
        bool straight = !hasSideExit && !rootU.mayMutate;
        for(int pc = header + 1; pc < exit - 1; ++pc) {
            if(!rootU.reachable[pc]) continue;
            if(analysis.facts[pc].target >= 0 || !analysis.facts[pc].fallthrough) straight = false;
            // An error after a store publishes the current scalar slots
            // with their entry tags. A temporary type change is unsafe.
            if(hasSideExit) {
                if(rootU.inState[pc][counterSlot].kind != GT_INT) return false;
                for(int cs : carrySlots)
                    if(rootU.inState[pc][cs] != rootU.entryArgs[cs]) return false;
            }
            if(analysis.facts[pc].writes.test(boundSlot)) return false;
            for(int i = 0; i < root->_stacksize; ++i) {
                if(!analysis.facts[pc].writes.test(i)) continue;
                if(live.test(i)) {
                    if(!rootU.entryArgs[i].numeric()) return false;
                } else {
                    writtenScratch[i] = true;
                }
            }
            const auto &ins = root->_instructions[pc];
            if(ins.op == _OP_CALL) {
                int winEnd = ins._arg2 + ins._arg3;
                auto cit = rootU.callUnit.find(pc);
                if(cit != rootU.callUnit.end()) {
                    auto *child = units[cit->second].proto;
                    winEnd = std::max(winEnd, ins._arg2 + (int)child->_stacksize);
                    // LeaveFrame clears the callee's top through the caller's
                    // top, inclusive. Only count calls every trip must make.
                    // A tail call can replace this frame with a smaller one.
                    if(straight && winEnd >= root->_stacksize &&
                       std::none_of(child->_instructions, child->_instructions + child->_ninstructions,
                           [](const SQInstruction &i) { return i.op == _OP_TAILCALL; }))
                        clearThrough = std::max(clearThrough, winEnd);
                }
                auto ctit = rootU.ctorUnit.find(pc);
                if(ctit != rootU.ctorUnit.end() && ctit->second >= 0)
                    winEnd = std::max(winEnd, ins._arg2 + (int)units[ctit->second].proto->_stacksize);
                for(int i = ins._arg2; i < winEnd && i < root->_stacksize; ++i) {
                    if(live.test(i)) return false;
                    writtenScratch[i] = true;
                }
            }
        }
        for(const auto &u : units) extent = std::max(extent, u.baseSlot + (int)u.proto->_stacksize);
        outputs.push_back({counterSlot, GT_INT, counterSlot});
        for(int cs : carrySlots) outputs.push_back({cs, rootU.entryArgs[cs].kind, cs});
        for(int i = 0; i < root->_stacksize; ++i) {
            if(!live.test(i) && writtenScratch[i]) outputs.push_back({i, GT_NULL, -1});
        }
        outputs.push_back({-1, GT_BOOL, -1}); // Covers both GET temp_reg swaps and failed-JCMP ref release.

        if(hasTableOps && (SQTable::RawNodeSize() != 40 || SQTable::RawNodeValueOffset() != 0 ||
                           SQTable::RawNodeKeyOffset() != 16))
            return false;

        if(!lower()) { sampleStack = nullptr; return false; }
        sampleStack = nullptr;
        for(auto &u : units) {
            std::vector<std::vector<GType>>().swap(u.inState);
            std::vector<bool>().swap(u.reachable);
        }
        return true;
    }

    bool prepare(SQVM *vm, SQObjectPtr *stack) {
        links.clear();
        if(!globals.empty() && _closure(vm->ci->_closure) != units.front().closure) return false;
        if(vm->_stackbase + extent + MIN_STACK_OVERHEAD >= (SQInteger)vm->_stack.size()) return false;
        SQSharedState *ss = vm->_sharedstate;
        for(const auto &w : witnesses) {
            auto &v = _weakref(w)->_obj;
            if(sq_type(v) == OT_NULL || (sq_type(v) == OT_CLOSURE && _closure(v)->_env)) return false;
        }
        if(sq_type(conversionKey) != OT_NULL &&
           sqjit_number_conversion_guard(_closure(vm->ci->_closure), &conversionKey) != SQ_JIT_NATIVE_RETURNED)
            return false;
        if(usesLength) {
            const auto *slot = _table(ss->_array_default_delegate)->GetRawSlot(ss->_array_len_key);
            if(!slot || sq_type(*slot) != OT_NATIVECLOSURE || sq_type(ss->_array_len_closure) != OT_NATIVECLOSURE ||
               _nativeclosure(*slot) != _nativeclosure(ss->_array_len_closure)) return false;
            const auto *fn = _nativeclosure(*slot);
            if(fn->_env || fn->_leaf || fn->_noutervalues || fn->_nparamscheck != 1 ||
               fn->_typecheck.size() != 1 || fn->_typecheck[0] != _RT_ARRAY ||
               !sq_nativeclosure_is_default_len(_nativeclosure(*slot))) return false;
        }
        if(allocatedNeedEpoch && ss->_jit_class_epoch != allocatedClassEpoch) return false;
        for(const auto &skv : schemas) {
            if(!skv.second.allocated) continue;
            SQClass *ac = skv.first;
            if(!ac->_locked || !ac->_all_scalar_defaults || ac->_udsize || ac->_hook) return false;
            // A static replacement can change a locked class's default from
            // integer to float while keeping every default scalar. Existing
            // instances still have the old tag, so scanning them cannot tell.
            const auto &tags = skv.second.defaultTags;
            if(tags.size() != ac->_defaultvalues.size()) return false;
            for(size_t f = 0; f < tags.size(); ++f) {
                const auto &value = ac->_defaultvalues[f].val;
                if(sq_type(value) != tags[f] || (tags[f] == OT_NULL && _rawval(value) != 0)) return false;
            }
        }
        for(const auto &m : methods) {
            const auto &cur = m.cls->_methods[m.index].val;
            if(sq_type(cur) != OT_CLOSURE || _closure(cur) != m.fn) return false;
        }
        for(const auto &cr : ctors) {
            if(cr.cls->_constructoridx != cr.idx) return false;
            if(cr.idx >= 0) {
                if(cr.idx >= (SQInteger)cr.cls->_methods.size()) return false;
                const auto &cur = cr.cls->_methods[cr.idx].val;
                if(sq_type(cur) != OT_CLOSURE || _closure(cur) != cr.fn || cr.fn->_env) return false;
            }
        }
        for(auto &g : globals) {
            if(g.shadowCls && (g.shadowCls->_members->GetRawSlot(g.key) || !g.shadowCls->MtGetIgnoresString()))
                return false;
            if(g.closure->_root != g.root || sq_type(g.root->_obj) != OT_TABLE) return false;
            SQObjectPtr *val = _table(g.root->_obj)->GetRawSlotHint(g.key, g.hint);
            if(!val) return false;
            if(g.cls) {
                if(sq_type(*val) != OT_CLASS || _class(*val) != g.cls) return false;
            } else if(g.fn) {
                if(sq_type(*val) != OT_CLOSURE || _closure(*val) != g.fn || g.fn->_env) return false;
            } else {
                return false;
            }
        }
        for(const auto &br : borrowedRoots) {
            if(sq_type(br.second->_obj) != OT_TABLE || sq_type(stack[br.first]) != OT_TABLE ||
               _table(stack[br.first]) != _table(br.second->_obj))
                return false;
        }
        for(SQString *key : absentArrayKeys) {
            if(sq_type(stack[0]) != OT_ARRAY || _table(ss->_array_default_delegate)->GetRawSlot(SQObjectPtr(key)))
                return false;
        }
        for(SQString *ak : absentKeys) {
            if(_table(ss->_instance_default_delegate)->GetRawSlot(SQObjectPtr(ak))) return false;
        }
        // Recheck closures used by inlined calls.
        for(const auto &cg : liveClosures) {
            if(sq_type(stack[cg.slot]) != OT_CLOSURE || _closure(stack[cg.slot]) != cg.fn)
                return false;
        }
        if(sq_type(stack[counterSlot]) != OT_INTEGER || sq_type(stack[boundSlot]) != OT_INTEGER) return false;
        if(_integer(stack[counterSlot]) >= _integer(stack[boundSlot])) return false;
        frame[counterSlot] = _integer(stack[counterSlot]);
        frame[boundSlot] = _integer(stack[boundSlot]);
        SQInteger minimumLength = requiredLength;
        for(int cs : carrySlots) {
            if(units[0].entryArgs[cs].kind == GT_FLOAT) {
                if(sq_type(stack[cs]) != OT_FLOAT) return false;
                frame[cs] = floatBits(_float(stack[cs]));
            } else {
                if(sq_type(stack[cs]) != OT_INTEGER) return false;
                frame[cs] = _integer(stack[cs]);
#if SQJIT_HAS_EXTERNAL_NATIVE
                if(positiveDivisors.test(cs) && frame[cs] <= 0) return false;
                if(indexDivisors.test(cs)) {
                    if(frame[counterSlot] < 0) return false;
                    if(powerOfTwoDivisors.test(cs) && (frame[cs] & (frame[cs] - 1))) return false;
                    minimumLength = std::max(minimumLength, frame[cs]);
                }
#endif
            }
        }

        const bool needPlainOwnership = hasPtrWrites || hasAlloc || hasTableWrites;
        Traversal scan;
        for(int slot : arrayRoots) {
            GType type = units[0].entryArgs[slot];
            if(sq_type(stack[slot]) != OT_ARRAY || !scanArray(scan, _array(stack[slot]), type)) return false;
            frame[slot] = (SQInteger)(intptr_t)_array(stack[slot]);
        }
        for(const auto &rs : rootSources) {
            const SQObjectPtr &v = stack[rs.slot];
            if(sq_type(v) != OT_INSTANCE || _instance(v)->_class != rs.cls) return false;
            SQInstance *inst = _instance(v);
            frame[rs.slot] = (SQInteger)(intptr_t)inst;
            if(!scan.enqueue(inst)) return false;
        }
        while(!scan.pending.empty()) {
            SQInstance *u = scan.pop();
            auto sIt = schemas.find(u->_class);
            if(sIt == schemas.end() || !scan.charge(sIt->second.fields.size())) return false;
            if(needPlainOwnership && (u->_weakref || u->_hook || u->_userpointer)) return false;
            for(const auto &fkv : sIt->second.fields) {
                const int fidx = fkv.first;
                const auto &fs = fkv.second;
                // Releasing an instance also drops unused fields. Check
                // their owners for observable hooks and weak references.
                if(!needPlainOwnership && !fs.read && !fs.written) continue;
                const SQObjectPtr &fv = u->_values[fidx];
                switch(fs.type.kind) {
                case GT_ARRAY: {
                    GType type = fs.type;
                    if(sq_type(fv) != OT_ARRAY || !scanArray(scan, _array(fv), type)) return false;
                    break;
                }
                case GT_FLOAT:
                    if(sq_type(fv) != OT_FLOAT) return false;
                    break;
                case GT_INT:
                    if(sq_type(fv) != OT_INTEGER) return false;
                    break;
                case GT_NULL:
                    if(sq_type(fv) != OT_NULL || _rawval(fv) != 0) return false;
                    break;
                case GT_INST:
                    if(sq_type(fv) == OT_NULL) {
                        if(_rawval(fv) != 0) return false;
                    } else if(sq_type(fv) == OT_INSTANCE && _instance(fv)->_class == fs.type.cls) {
                        if(!scan.enqueue(_instance(fv))) return false;
                    } else {
                        return false;
                    }
                    if(fs.written && batchLinks()) {
                        if(links.size() >= MaxLinks) return false;
                        links.push_back({&fv, sq_type(fv) == OT_INSTANCE ? _instance(fv) : nullptr});
                    }
                    break;
                case GT_TABLE: {
                    if(sq_type(fv) != OT_TABLE) return false;
                    SQTable *tbl = _table(fv);
                    if(!scan.charge(tbl->Capacity())) return false;
                    if(tbl->_delegate || tbl->_weakref || tbl->_jit_epoch_guard) return false;
                    for(int m = 0; m < tbl->Capacity(); ++m) {
                        const SQObjectPtr *k = nullptr, *tv = nullptr;
                        if(!tbl->RawSlotAt(m, &k, &tv)) continue;
                        if(sq_type(*k) != OT_INTEGER || sq_type(*tv) != OT_INSTANCE ||
                           _instance(*tv)->_class != fs.type.cls)
                            return false;
                        if(!scan.enqueue(_instance(*tv))) return false;
                    }
                    break;
                }
                default: return false;
                }
            }
        }
        // The minimum is across all reachable arrays, so aliases and
        // a changed receiver cannot invalidate an elided bounds check.
        if(scan.shortestArray < minimumLength) return false;
        for(const auto &c : caches)
            if(sq_type(c.site->_owner) != OT_NULL &&
               (sq_type(c.site->_owner) != OT_CLASS || _class(c.site->_owner) != c.cls))
                return false;
        for(int i = root->_stacksize; i <= extent; ++i) {
            if(sq_type(stack[i]) == OT_NULL) continue;
            if(i > clearThrough || !sq_isnumeric(stack[i])) return false;
        }
        auto oldObj = [&](const OuterOutput &o) -> SQObjectPtr & { return o.slot < 0 ? vm->temp_reg : stack[o.slot]; };
        for(const auto &o : outputs) {
            const auto &v = oldObj(o);
            if(!ISREFCOUNTED(sq_type(v))) continue;
            // Interning does not add an owner or a release hook. The VM
            // cannot observe removal until publication unless a weak
            // reference can see the last owner disappear.
            if(sq_type(v) == OT_STRING && !_string(v)->_weakref) continue;
            SQUnsignedInteger lost = 0;
            for(const auto &other : outputs)
                if(sq_type(oldObj(other)) == sq_type(v) && _rawval(oldObj(other)) == _rawval(v)) ++lost;
            if(_refcounted(v)->_uiRef <= lost) return false;
        }
        return true;
    }

    SQInteger execute(SQVM *vm, SQObjectPtr *stack, SQInteger *next, SQJitContext &ctx) {
        try {
            if(!prepare(vm, stack)) return SQ_JIT_NATIVE_GUARD_FAILED;
        } catch(const std::bad_alloc &) {
            return SQ_JIT_NATIVE_GUARD_FAILED;
        }
        for(auto &c : caches) {
            c.site->SetOwner(c.cls);
            c.site->_kind = c.kind;
            c.site->_index = c.index;
        }
        ExecCtx ectx{};
        SQInteger failCode = reinterpret_cast<SQInteger (*)(SQInteger *, ExecCtx *)>(body.Entry())(
            frame.data(), &ectx);
        if(!links.empty()) publishLinks();
        if(failCode != 0) {
            // Drop remaining owned locals exactly once on an exceptional exit.
            for(int fsl : allOwnedInstSlots) {
                SQInstance *p = (SQInstance *)(intptr_t)frame[fsl];
                frame[fsl] = 0;
                if(p && --p->_uiRef == 0) p->Release();
            }
            if(!ectx.didMutate) {
                // No writes yet. Restore the header and let the VM replay the trip.
                stack[counterSlot] = ectx.savedCounter;
                for(size_t k = 0; k < carrySlots.size() && k < MaxCarry; ++k)
                    publish(stack, carrySlots[k], ectx.savedCarry[k]);
                *next = header;
                return SQ_JIT_NATIVE_SIDE_EXIT;
            }
            // A write has already been committed. Publish outer scalars
            // and raise the error without replaying this iteration.
            stack[counterSlot] = frame[counterSlot];
            for(int cs : carrySlots) publish(stack, cs, frame[cs]);
            const size_t idx = (size_t)(failCode - 1);
            if(idx < errSites.size()) {
                const ErrSite &es = errSites[idx];
                if(es.kind == ERR_NULL_GET && es.keyStr) vm->Raise_IdxError(SQObjectPtr(es.keyStr));
                else if(es.kind == ERR_NULL_SET) vm->Raise_Error(_SC("trying to set 'null'"));
                else vm->Raise_IdxError(SQObjectPtr(ectx.errKey));
            } else {
                vm->Raise_Error(_SC("native graph loop runtime error"));
            }
            return SQ_JIT_NATIVE_ERROR;
        }
        // The entry guards and the native body have both succeeded.
        for(int i = root->_stacksize; i <= clearThrough; ++i) stack[i].Null();
        for(const auto &o : outputs) {
            if(o.slot < 0) {
                if(usesTempReg || ISREFCOUNTED(sq_type(vm->temp_reg))) vm->temp_reg = false;
                continue;
            }
            auto &dest = stack[o.slot];
            if(o.kind == GT_INT || o.kind == GT_FLOAT) publish(stack, o.slot, frame[o.frameSlot]);
            else if(o.kind == GT_BOOL) dest = (o.frameSlot >= 0 && frame[o.frameSlot] != 0);
            else dest.Null();
        }
        *next = exit;
        if(ctx.trace && callbackSlot >= 0 && !reportedCallback) {
            reportedCallback = true;
            scprintf(_SC("[sqjit] executed graph callback %s\n"),
                     sqjit_diag_proto_name(callbackClosure->_function));
        }
        return SQ_JIT_NATIVE_RETURNED;
    }
};

static SQInstance *gl_create_instance(SQClass *cls)
{
    SQInstance *inst = cls->CreateInstance();
    if(inst) inst->_uiRef = 1; // The compiled body owns the initial reference.
    return inst;
}

static SQInstance *gl_table_delete_int(SQTable *tbl, SQInteger key)
{
    SQObjectPtr k(key);
    SQObjectPtr *slot = tbl->GetRawSlot(k);
    if(!slot || sq_type(*slot) != OT_INSTANCE) return nullptr;
    SQInstance *inst = _instance(*slot);
    __ObjAddRef(inst); // Keep the result alive across removal.
    tbl->Remove(k);
    return inst;
}

#if SQJIT_HAS_X64_NATIVE
#include "sqjit_backend_x64_graph_emit.inc"
#else
#include "sqjit_backend_aarch64_graph_emit.inc"
#endif

} // namespace
