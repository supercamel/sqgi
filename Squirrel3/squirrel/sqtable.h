/*  see copyright notice in squirrel.h */
#ifndef _SQTABLE_H_
#define _SQTABLE_H_
/*
* The following code is based on Lua 4.0 (Copyright 1994-2002 Tecgraf, PUC-Rio.)
* http://www.lua.org/copyright.html#4
* http://www.lua.org/source/4.0.1/src_ltable.c.html
*/

#include "sqstring.h"
#include <stddef.h>


#define hashptr(p)  ((SQHash)(((SQInteger)p) >> 3))

inline SQHash HashObj(const SQObject &key)
{
    switch(sq_type(key)) {
        case OT_STRING:     return _string(key)->Hash();
        case OT_FLOAT: {
            SQFloat f = _float(key);
            if(f == 0) f = 0;
            SQHash h = 0;
            memcpy(&h, &f, sizeof(f) < sizeof(h) ? sizeof(f) : sizeof(h));
            return h;
        }
        case OT_BOOL: case OT_INTEGER:  return (SQHash)((SQInteger)_integer(key));
        default:            return hashptr(key._unVal.pRefCounted);
    }
}

struct SQTable : public SQDelegable
{
private:
    struct _HashNode
    {
        _HashNode() { next = NULL; }
        SQObjectPtr val;
        SQObjectPtr key;
        _HashNode *next;
    };
    _HashNode *_firstfree;
    _HashNode *_nodes;
    SQInteger _numofnodes;
    SQInteger _usednodes;
public:
    bool _jit_epoch_guard;
private:

///////////////////////////
    bool FinishInsertion(_HashNode *bucket, _HashNode *node);
    void AllocNodes(SQInteger nSize);
    void Rehash(bool force);
    SQTable(SQSharedState *ss, SQInteger nInitialSize);
    void _ClearNodes();
public:
    // Internal native-code layout, rebuilt with the runtime. A cached index is
    // only a hint: bounds, key identity and value type must be checked before
    // loading from the current receiver. Never keep a node across callbacks.
    static SQInteger RawNodesOffset() {
        return (SQInteger)(size_t)&(((SQTable *)0)->_nodes);
    }
    static SQInteger RawNodeCountOffset() {
        return (SQInteger)(size_t)&(((SQTable *)0)->_numofnodes);
    }
    static SQInteger RawNodeSize() { return sizeof(_HashNode); }
    static SQInteger RawNodeKeyOffset() { return offsetof(_HashNode, key); }
    static SQInteger RawNodeValueOffset() { return offsetof(_HashNode, val); }
    static SQTable* Create(SQSharedState *ss,SQInteger nInitialSize)
    {
        SQTable *newtable = (SQTable*)SQ_CONTAINER_ALLOC(ss, sizeof(SQTable));
        new (newtable) SQTable(ss, nInitialSize);
        newtable->_delegate = NULL;
        return newtable;
    }
    void Finalize();
    SQTable *Clone();
    ~SQTable()
    {
        SetDelegate(NULL);
        REMOVE_FROM_CHAIN(&_sharedstate->_gc_chain, this);
        for (SQInteger i = 0; i < _numofnodes; i++) _nodes[i].~_HashNode();
        SQ_CONTAINER_FREE(_sharedstate, _nodes, _numofnodes * sizeof(_HashNode));
    }
#ifndef NO_GARBAGE_COLLECTOR
    void Mark(SQCollectable **chain);
    SQObjectType GetType() {return OT_TABLE;}
#endif
    inline _HashNode *_Get(const SQObject &key,SQHash hash)
    {
        _HashNode *n = &_nodes[hash];
        do{
            if(_rawval(n->key) == _rawval(key) && sq_type(n->key) == sq_type(key)){
                return n;
            }
            if(sq_type(n->key) == OT_STRING && sq_type(key) == OT_STRING) {
                // Insertion and lookup both selected the bucket via Hash().
                // Equal hashes still need a byte comparison for collisions.
                auto *stored = _string(n->key);
                auto *probe = _string(key);
                assert(stored->_hashvalid && probe->_hashvalid);
                if(stored->_hash == probe->_hash && stored->_len == probe->_len &&
                    !memcmp(stored->_val, probe->_val, sq_rsl(probe->_len))) return n;
            }
        }while((n = n->next));
        return NULL;
    }
    //for compiler use
    inline bool GetStr(const SQChar* key,SQInteger keylen,SQObjectPtr &val)
    {
        SQHash hash = _hashstr(key,keylen);
        _HashNode *n = &_nodes[hash & (_numofnodes - 1)];
        _HashNode *res = NULL;
        do{
            if(sq_type(n->key) == OT_STRING && _string(n->key)->_len == keylen &&
                !memcmp(_stringval(n->key), key, sq_rsl(keylen))) {
                res = n;
                break;
            }
        }while((n = n->next));
        if (res) {
            val = _realval(res->val);
            return true;
        }
        return false;
    }
    bool Get(const SQObjectPtr &key,SQObjectPtr &val);
    bool GetRaw(const SQObjectPtr &key,SQObjectPtr &val);
    // Borrowed storage: valid only until a structural mutation or callback.
    // Unlike Get(), this preserves weakref tags and does not retain the value.
    SQObjectPtr *GetRawSlot(const SQObject &key)
    {
        if(sq_type(key) == OT_NULL) return NULL;
        _HashNode *n = _Get(key, HashObj(key) & (_numofnodes - 1));
        return n ? &n->val : NULL;
    }
    // Borrowed equivalent of GetCachedSlot. The hint owns no table or slot;
    // validate its key on every use, including after rehash/deletion or when
    // the caller switches to another table with a different layout.
    SQObjectPtr *GetRawSlotHint(const SQObjectPtr &key,SQInteger &hint)
    {
        if(sq_type(key)==OT_NULL)return NULL;
        if(hint>=0 && hint<_numofnodes && sq_type(_nodes[hint].key)==sq_type(key) &&
           _rawval(_nodes[hint].key)==_rawval(key))return &_nodes[hint].val;
        _HashNode *n=_Get(key,HashObj(key)&(_numofnodes-1));
        hint=n ? n-_nodes : -1;
        return n ? &n->val : NULL;
    }
    bool GetCacheSlot(const SQObjectPtr &key,SQInteger &index,SQObjectPtr &val);
    // Receiver-independent hint: validate the key, not a table's identity or
    // layout version. Equal, non-identical strings may miss this fast path;
    // the normal lookup still provides content equality on a miss.
    bool GetCachedSlot(SQInteger index,const SQObjectPtr &key,SQObjectPtr &val)
    {
        if(index < 0 || index >= _numofnodes || sq_type(key) == OT_NULL ||
            sq_type(_nodes[index].key) != sq_type(key) ||
            _rawval(_nodes[index].key) != _rawval(key)) {
            return false;
        }
        val = _realval(_nodes[index].val);
        return true;
    }
    void Remove(const SQObjectPtr &key);
    inline SQInteger Capacity() const { return _numofnodes; }
    inline bool RawSlotAt(SQInteger idx, const SQObjectPtr **out_key, const SQObjectPtr **out_val) const {
        if((SQUnsignedInteger)idx >= (SQUnsignedInteger)_numofnodes) return false;
        const _HashNode *n = &_nodes[idx];
        if(sq_type(n->key) == OT_NULL) return false;
        *out_key = &n->key;
        *out_val = &n->val;
        return true;
    }
    bool Set(const SQObjectPtr &key, const SQObjectPtr &val);
    //returns true if a new slot has been created false if it was already present
    bool NewSlot(const SQObjectPtr &key,const SQObjectPtr &val);
    // Fast path for fresh string-keyed insertion (moves val on empty main bucket).
    inline bool NewSlotStrMove(const SQObjectPtr &key, SQObjectPtr &val)
    {
        SQHash h = _string(key)->Hash() & (_numofnodes - 1);
        _HashNode *mp = &_nodes[h];
        if (!_jit_epoch_guard && sq_type(mp->key) == OT_NULL && mp->next == NULL && mp != _firstfree) {
            mp->key = key;
            _Swap(mp->val, val);
            _usednodes++;
            return true;
        }
        bool created = NewSlot(key, val);
        val.Null();
        return created;
    }
    SQInteger Next(bool getweakrefs,const SQObjectPtr &refpos, SQObjectPtr &outkey, SQObjectPtr &outval);

    SQInteger CountUsed(){ return _usednodes;}
    void Clear();
    void Release()
    {
#ifndef NO_GARBAGE_COLLECTOR
        SQSharedState *ss = _sharedstate;
#endif
        this->~SQTable();
        SQ_CONTAINER_FREE(ss, this, sizeof(SQTable));
    }

};

#endif //_SQTABLE_H_
