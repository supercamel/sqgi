#include "sqpcheader.h"
#include "sqvm.h"
#include "sqfuncproto.h"
#include "sqclosure.h"
#include "sqmemberslot.h"
#include "sqmembercache.h"
#include "sqarray.h"
#include <stdio.h>
#include <string>
#define CHECK(c, msg) do { if(!(c)) { fprintf(stderr, "FAIL: %s\n", msg); ++rc; } } while(0)
int main()
{
    int rc = 0;
    SQVM *v = sq_open(64);
    {
        SQObjectPtr owner(SQTable::Create(v->_sharedstate, 0));
        auto *t = _table(owner);
        SQObjectPtr value(SQArray::Create(v->_sharedstate, 0));
        SQObjectPtr weak(_array(value)->GetWeakRef(OT_ARRAY));
        CHECK(!t->Set(SQObjectPtr(), value), "null cannot address an unused bucket");
        t->Remove(SQObjectPtr());
        CHECK(t->CountUsed() == 0 && _array(value)->_uiRef == 1,
            "null mutation leaves size and references alone");
        for(SQInteger i = 0; i < 256; ++i) {
            SQObjectPtr key(i);
            CHECK(t->NewSlot(key, i % 2 ? weak : value),
                "inserting a new key reports success even at a resize boundary");
            CHECK(!t->NewSlot(key, i % 2 ? weak : value) && t->CountUsed() == i + 1,
                "replacing a key leaves the count unchanged");
        }
        CHECK(_array(value)->_uiRef == 129, "growth retains exactly one reference per strong slot");
        for(SQInteger i = 0; i < 256; ++i) {
            SQObjectPtr key(i);
            auto *slot = t->GetRawSlot(key);
            CHECK(slot && sq_type(*slot) == (i % 2 ? OT_WEAKREF : OT_ARRAY) &&
                _rawval(*slot) == _rawval(i % 2 ? weak : value), "growth and shrink keep the raw value");
            t->Remove(key);
        }
        CHECK(t->CountUsed() == 0 && _array(value)->_uiRef == 1, "all transferred owners released");

        SQObjectPtr zero((SQInteger)0), four((SQInteger)4), three((SQInteger)3);
        t->NewSlot(zero, zero);
        t->NewSlot(four, value);
        // 4 collides with 0 in a four-slot table, so it occupies slot 3.
        auto *source = t->GetRawSlot(four);
        CHECK(source && t->NewSlot(three, *source), "insert from a displaced slot");
        SQObjectPtr found;
        CHECK(t->Get(three, found) && _rawval(found) == _rawval(value) &&
            t->Get(four, found) && _rawval(found) == _rawval(value),
            "both keys retain the aliased value during relocation");
        t->Remove(zero);
        CHECK(!t->NewSlot(four, three) && t->CountUsed() == 2 &&
            t->Get(four, found) && _integer(found) == 3, "replacement finds a key past a deleted head");
    }
    {
        SQObjectPtr owner(SQTable::Create(v->_sharedstate, 16));
        auto *t = _table(owner);
        t->_jit_epoch_guard = true;
        for(int i = 0; i < 32; ++i) {
            SQChar text[32];
            scsprintf(text, 32, _SC("k%d"), i);
            SQObjectPtr key(SQString::Create(v->_sharedstate, text)), val((SQInteger)i);
            auto epoch = v->_sharedstate->_jit_class_epoch;
            CHECK(t->NewSlotStrMove(key, val) && sq_type(val) == OT_NULL &&
                v->_sharedstate->_jit_class_epoch == epoch + 1,
                "a guarded move publishes one mutation even on resize");
        }
    }
    {
        // Compare with independent storage while keys share just four home
        // buckets. Keep deleting and reinserting so rebuilds also see holes.
        SQObjectPtr owner(SQTable::Create(v->_sharedstate, 0));
        auto *t = _table(owner);
        SQInteger model[64] = {};
        SQUnsignedInteger state = 73;
        for(SQInteger step = 1; step <= 4096; ++step) {
            state = (state * 1664525 + 1013904223) & 0xffffffffu;
            SQInteger i = (state >> 16) % 64;
            SQObjectPtr key(128 * i + i % 4);
            if(state & 0x80) {
                t->Remove(key);
                model[i] = 0;
            } else {
                CHECK(t->NewSlot(key, SQObjectPtr(step)) == (model[i] == 0),
                    "insertion agrees with independent membership");
                model[i] = step;
            }
            SQInteger count = 0;
            for(SQInteger k = 0; k < 64; ++k) {
                SQObjectPtr val;
                bool present = t->Get(SQObjectPtr(128 * k + k % 4), val);
                CHECK(present == (model[k] != 0) && (!present || _integer(val) == model[k]),
                    "collision chain retains all live entries");
                if(model[k]) ++count;
            }
            CHECK(t->CountUsed() == count, "slot count matches independent model");
        }
    }
    {
        // At length 32 the string hash samples odd positions. These keys
        // differ only at byte zero, so even their full hashes collide.
        SQObjectPtr owner(SQTable::Create(v->_sharedstate, 0));
        auto *t = _table(owner);
        auto makeKey = [v](SQChar first) {
            SQObjectPtr key(SQString::CreateUninterned(v->_sharedstate, 32));
            _string(key)->_val[0] = first;
            for(int i = 1; i < 32; ++i) _string(key)->_val[i] = (SQChar)i;
            return key;
        };
        auto a = makeKey('a'), b = makeKey('b');
        CHECK(t->NewSlot(a, SQObjectPtr((SQInteger)7)) && t->NewSlot(b, SQObjectPtr((SQInteger)8)),
            "same hash and length with distinct bytes creates two slots");
        CHECK(_string(a)->Hash() == _string(b)->Hash(), "intentional full hash collision");
        SQObjectPtr val;
        CHECK(t->Get(makeKey('a'), val) && _integer(val) == 7 &&
            t->Get(makeKey('b'), val) && _integer(val) == 8 && !t->Get(makeKey('c'), val),
            "fresh equal strings resolve by content and colliding misses stay absent");
        CHECK(!t->NewSlot(makeKey('b'), a) && t->CountUsed() == 2, "equal string replacement");
        t->Remove(makeKey('a'));
        CHECK(t->Get(makeKey('b'), val) && _rawval(val) == _rawval(a),
            "colliding string remains after deletion");
    }
    {
        SQObjectPtr table(SQTable::Create(v->_sharedstate, 0));
        SQObjectPtr key(SQString::Create(v->_sharedstate, _SC("record")));
        SQObjectPtr value(SQArray::Create(v->_sharedstate, 2)), fetched;
        _table(table)->NewSlot(key, value);
        SQInteger index = -1;
        CHECK(_table(table)->GetCacheSlot(key, index, fetched), "cache field location");
        SQObjectPtr *slot = sq_member_raw_slot(table, key);
        SQUnsignedInteger references = _array(value)->_uiRef;
        SQInteger raw_hint=-1;
        CHECK(_table(table)->GetRawSlotHint(key,raw_hint)==slot &&
            _table(table)->GetRawSlotHint(key,raw_hint)==slot && _array(value)->_uiRef==references,
            "raw hint borrows without retaining the owner or value");
        CHECK(slot && _array(*slot) == _array(value) && _array(value)->_uiRef == references,
            "raw slot lookup borrows without copying its value");
        _table(table)->Set(key, SQObjectPtr((SQInteger)42));
        CHECK(_table(table)->GetCachedSlot(index, key, fetched) && _integer(fetched) == 42,
            "value replacement keeps the cached location and reads the new value");
        _table(table)->NewSlot(key, value);
        CHECK(_table(table)->GetCachedSlot(index, key, fetched) && _array(fetched) == _array(value),
            "existing-slot newslot also preserves the location");
        SQObjectPtr weak(_array(value)->GetWeakRef(OT_ARRAY));
        *sq_member_raw_slot(table, key) = weak;
        CHECK(sq_type(*_table(table)->GetRawSlotHint(key,raw_hint))==OT_WEAKREF,
            "raw hint does not dereference weak values");
        CHECK(sq_type(*sq_member_raw_slot(table, key)) == OT_WEAKREF &&
            _table(table)->GetCachedSlot(index, key, fetched) && _array(fetched) == _array(value),
            "raw stores preserve weakref tags while cached reads dereference them");
        fetched.Null(); value.Null();
        CHECK(sq_type(*sq_member_raw_slot(table, key)) == OT_WEAKREF &&
            _table(table)->GetCachedSlot(index, key, fetched) && sq_type(fetched) == OT_NULL,
            "dead weakref stays raw and reads as null");
        for(SQInteger n = 0; n < 200; ++n) _table(table)->NewSlot(SQObjectPtr(n), SQObjectPtr(n));
        CHECK(!_table(table)->GetCachedSlot(index, key, fetched) || sq_type(fetched) == OT_NULL,
            "old hint either misses or reads the correct field after rehash");
        CHECK(_table(table)->GetCacheSlot(key, index, fetched), "refresh after rehash");
        _table(table)->Remove(key);
        CHECK(!_table(table)->GetCachedSlot(index, key, fetched) && !sq_member_raw_slot(table, key),
            "removing a field invalidates caches and raw lookup");
        CHECK(!sq_member_raw_slot(table, SQObjectPtr()), "null does not resolve an unused slot");
        SQObjectPtr klass(SQClass::Create(v->_sharedstate, NULL));
        _class(klass)->NewSlot(v->_sharedstate, key, SQObjectPtr((SQInteger)9), false);
        SQObjectPtr instance(_class(klass)->CreateInstance());
        slot = sq_member_raw_slot(instance, key);
        CHECK(slot && _integer(*slot) == 9, "borrow a class field");
        if(slot) *slot = (SQInteger)11;
        CHECK(_instance(instance)->Get(key, fetched) && _integer(fetched) == 11, "raw instance field store");
    }
    {
        SQMemberCache cache;
        SQObjectPtr table(SQTable::Create(v->_sharedstate, 8));
        SQObjectPtr other(SQTable::Create(v->_sharedstate, 8));
        SQObjectPtr key((SQInteger)1), fetched;
        for(SQInteger n = 0; n < 6; ++n) {
            _table(table)->NewSlot(SQObjectPtr(n), SQObjectPtr(n + 10));
            _table(other)->NewSlot(SQObjectPtr(5 - n), SQObjectPtr(25 - n));
        }
        CHECK(sq_member_cache_fill(&cache, table, key, fetched) && _integer(fetched) == 11,
            "fill checked table hint");
        CHECK(sq_member_cache_hit(&cache, other, key, fetched) && _integer(fetched) == 21,
            "reuse hint across receivers with different insertion orders");
        CHECK(sq_type(cache._owner) == OT_NULL && !_table(table)->_weakref && !_table(other)->_weakref,
            "table hints neither retain nor allocate weak references to receivers");
        _table(table)->Remove(key);
        _table(table)->NewSlot(SQObjectPtr((SQInteger)9), SQObjectPtr((SQInteger)99));
        CHECK(!sq_member_cache_hit(&cache, table, key, fetched),
            "a colliding new key at the old index cannot produce a stale hit");
        CHECK(sq_member_cache_hit(&cache, table, SQObjectPtr((SQInteger)9), fetched) && _integer(fetched) == 99,
            "hint checks the requested key even when it changes");
        SQObjectPtr tiny(SQTable::Create(v->_sharedstate, 0));
        _table(tiny)->NewSlot(SQObjectPtr(true), SQObjectPtr((SQInteger)77));
        CHECK(!sq_member_cache_hit(&cache, tiny, key, fetched), "key types must match, not just raw bits");
        CHECK(!_table(tiny)->GetCachedSlot(-1, key, fetched) &&
            !_table(tiny)->GetCachedSlot(6, key, fetched) &&
            !_table(tiny)->GetCachedSlot(0, SQObjectPtr(), fetched),
            "negative, out-of-bounds and null-key hints miss safely");
        _table(other)->Clear();
        CHECK(!sq_member_cache_hit(&cache, other, key, fetched), "clearing a table invalidates its hint");
        table.Null(); other.Null();
        CHECK(!sq_member_cache_hit(&cache, table, key, fetched), "dead or non-table receiver misses safely");

        SQObjectPtr field(SQString::Create(v->_sharedstate, _SC("value")));
        SQObjectPtr klass(SQClass::Create(v->_sharedstate, NULL));
        _class(klass)->NewSlot(v->_sharedstate, field, SQObjectPtr((SQInteger)31), false);
        SQObjectPtr instance(_class(klass)->CreateInstance());
        CHECK(sq_member_cache_fill(&cache, instance, field, fetched) &&
            sq_member_cache_hit(&cache, instance, field, fetched) && _integer(fetched) == 31,
            "a table access site can switch to an instance field cache");
        SQUnsignedInteger refs = _class(klass)->_uiRef;
        _table(tiny)->NewSlot(field, SQObjectPtr((SQInteger)41));
        CHECK(!sq_member_cache_hit(&cache, tiny, field, fetched) &&
            sq_member_cache_fill(&cache, tiny, field, fetched) && _integer(fetched) == 41 &&
            sq_type(cache._owner) == OT_NULL && _class(klass)->_uiRef == refs - 1,
            "switching back to a table releases the cached class layout");
    }
    {
        // Keep stale hints across receiver changes, rehashes, shrinking,
        // deletes and same-hash collisions; compare every read to lookup.
        SQObjectPtr tables[17];
        SQMemberCache hints[32];
        SQInteger raw_hints[32];
        for(auto &hint:raw_hints)hint=-1;
        for(int n = 0; n < 17; ++n) tables[n] = SQTable::Create(v->_sharedstate, n * 4);
        SQUnsignedInteger state = 83;
        for(SQInteger n = 0; n < 4096; ++n) {
            state = (state * 1664525 + 1013904223) & 0xffffffffu;
            SQObjectPtr &table = tables[(state >> 8) % 17];
            SQObjectPtr key((SQInteger)((state >> 16) % 32));
            if(n % 127 == 0) _table(table)->Clear();
            else if(n % 7 == 0) _table(table)->Remove(key);
            else _table(table)->NewSlot(key, SQObjectPtr(n));
            for(SQInteger k = 0; k < 32; ++k) {
                SQObjectPtr probe(k), actual, expected;
                bool found = sq_member_cache_hit(&hints[k], table, probe, actual) ||
                    sq_member_cache_fill(&hints[k], table, probe, actual);
                bool exists = _table(table)->Get(probe, expected);
                auto raw=_table(table)->GetRawSlotHint(probe,raw_hints[k]);
                CHECK((raw!=NULL)==exists && (!raw ||
                    (sq_type(*raw)==sq_type(expected) && _rawval(*raw)==_rawval(expected))),
                    "borrowed hints agree with lookup across receiver and structural changes");
                CHECK(found == exists && (!found ||
                    (sq_type(actual) == sq_type(expected) && _rawval(actual) == _rawval(expected))),
                    "checked hints agree with lookup during structural mutation");
            }
        }
    }
    std::basic_string<SQChar> source = _SC("function access(t) { local x=0;");
    for(int n = 0; n < 100; ++n) source += _SC("x=x+1;");
    source += _SC("return t.value }\n"
        "local t={value=7}; if(access(t)!=7) throw \"initial cache\";\n"
        "for(local i=0;i<1000;i++) t[i]<-i; if(access(t)!=7) throw \"rehash\";\n"
        "t.value=11; if(access(t)!=11) throw \"replacement\";\n"
        "delete t.value; t.setdelegate({value=13}); if(access(t)!=13) throw \"delegate fallback\";\n"
        "t.value<-17; if(access(t)!=17) throw \"new slot\";\n"
        "local other={value=19}; for(local i=0;i<5;i++) { if(access(other)!=19 || access(t)!=17) throw \"alternating receivers\"; }\n");
    source += _SC("function invoke(t) { local x=0;");
    for(int n = 0; n < 100; ++n) source += _SC("x=x+1;");
    source += _SC("return t.read() }\n"
        "local records=[]; for(local i=0;i<31;i++) { local r={};"
        "for(local j=0;j<i;j++) r[j]<-j;"
        "r.value<-i; r.read<-function(){return this.value}; records.append(r); }\n"
        "for(local round=0;round<3;round++) foreach(r in records)"
        "if(invoke(r)!=r.value) throw \"method receiver hint\";\n"
        "local r=records[7]; r.read=function(){return this.value+100};"
        "if(invoke(r)!=107) throw \"method replacement\";\n"
        "delete r.read; r.setdelegate({read=function(){return this.value+200}});"
        "if(invoke(r)!=207) throw \"method delegate\";\n"
        "r.setdelegate({_get=function(k){if(k==\"read\") return function(){return this.value+300}; throw k}});"
        "if(invoke(r)!=307) throw \"method metamethod\";\n");
    CHECK(SQ_SUCCEEDED(sq_compilebuffer(v, source.c_str(), source.size(), _SC("member-cache"), SQTrue)), "compile cache workload");
    sq_pushroottable(v);
    CHECK(SQ_SUCCEEDED(sq_call(v, 1, SQFalse, SQTrue)), "cache preserves rehash, mutation, delegate and receiver behavior");
    sq_pop(v, 1);
    sq_pushroottable(v); sq_pushstring(v, _SC("access"), -1);
    CHECK(SQ_SUCCEEDED(sq_get(v, -2)), "find cached function");
    HSQOBJECT obj; sq_getstackobj(v, -1, &obj);
    if(sq_type(obj) == OT_CLOSURE) {
        SQFunctionProto *p = _closure(obj)->_function;
        CHECK(p->_membercache.size() == 1, "allocate cache records only for access sites");
        CHECK(p->_membercache_offsets.size() == (SQUnsignedInteger)p->_ninstructions, "sparse IP lookup is built once");
        CHECK(p->_membercache.size() * sizeof(SQMemberCache) + p->_membercache_offsets.size() * sizeof(SQInt32) <
            (SQUnsignedInteger)p->_ninstructions * sizeof(SQMemberCache), "sparse cache uses less memory than instruction-wide records");
        CHECK(sq_type(p->_membercache[0]._owner) == OT_NULL,
            "table cache stores no receiver after its lifetime ends");
    }
    // Probe holes first and visit both ends before iterating. A dense
    // chain of accesses and a sparse function must have identical rules.
    for(int sites : {0, 1, 254, 255, 256, 513}) {
        for(int gap : {1, 3}) {
            const SQInteger count = gap * sites + 1;
            SQObjectPtr owner(SQFunctionProto::Create(v->_sharedstate, count, 0, 0, 0, 0, 0, 0, 0));
            auto *p = _funcproto(owner);
            for(SQInteger i = 0; i < count; ++i)
                p->_instructions[i] = SQInstruction(_OP_MOVE);
            for(int i = 0; i < sites; ++i)
                p->_instructions[1 + i*gap] = SQInstruction(i % 2 ? _OP_GETK : _OP_PREPCALLK);
            CHECK(!p->MemberCacheAt(-1) && !p->MemberCacheAt(count), "reject out-of-range instructions");
            CHECK(!p->MemberCacheAt(0), "non-member instructions have no cache record");
            CHECK(p->_membercache.size() == (SQUnsignedInteger)sites, "allocate exactly one record per site");
            for(int i = sites-1; i >= 0; --i) {
                auto *cell = p->MemberCacheAt(1 + i*gap);
                CHECK(cell == &p->_membercache[i], "lookups use their own stable record");
                if(cell) cell->_index = i;
            }
            for(int i = 0; i < sites; ++i) {
                auto *cell = p->MemberCacheAt(1 + i*gap);
                CHECK(cell && cell->_index == i, "later probes preserve earlier entries");
                if(gap > 1) CHECK(!p->MemberCacheAt(2 + i*gap), "holes cannot alias an access");
            }
        }
    }
    sq_close(v);
    return rc ? 1 : 0;
}
