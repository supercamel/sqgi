/*
see copyright notice in squirrel.h
*/
#include "sqpcheader.h"
#include "sqvm.h"
#include "sqtable.h"
#include "sqfuncproto.h"
#include "sqclosure.h"

static void sqtable_on_epoch_guard_mutate(SQTable *self, SQSharedState *ss) {
    ss->_jit_class_epoch++;
    if(sq_type(ss->_array_default_delegate) == OT_TABLE && _table(ss->_array_default_delegate) == self) {
        if(!self->Get(ss->_array_len_key, ss->_array_len_closure)) ss->_array_len_closure.Null();
        if(!self->Get(ss->_array_push_key, ss->_array_push_closure)) ss->_array_push_closure.Null();
        if(!self->Get(ss->_array_append_key, ss->_array_append_closure)) ss->_array_append_closure.Null();
    }
}

SQTable::SQTable(SQSharedState *ss,SQInteger nInitialSize)
{
    SQUnsignedInteger pow2size = MINPOWER2;
    const SQUnsignedInteger maxpow2 = (SQUnsignedInteger)1 << (sizeof(SQInteger) * 8 - 2);
    SQUnsignedInteger target = nInitialSize > 0 ? (SQUnsignedInteger)nInitialSize : 0;
    if(target > maxpow2) target = maxpow2;
    while(target > pow2size) pow2size = pow2size << 1;
    INIT_CHAIN();
    AllocNodes((SQInteger)pow2size);
    _usednodes = 0;
    _jit_epoch_guard = false;
    _delegate = NULL;
    ADD_TO_CHAIN(&_sharedstate->_gc_chain,this);
}

void SQTable::Remove(const SQObjectPtr &key)
{

    if(sq_type(key) == OT_NULL) return;
    _HashNode *n = _Get(key, HashObj(key) & (_numofnodes - 1));
    if (n) {
        SQObjectPtr oldval, oldkey;
        _Swap(oldval, n->val);
        _Swap(oldkey, n->key);
        _usednodes--;
        if (_usednodes <= _numofnodes / 8 && _numofnodes > MINPOWER2)
            Rehash(false);
        if (_jit_epoch_guard && _sharedstate) sqtable_on_epoch_guard_mutate(this, _sharedstate);
    }
}

void SQTable::AllocNodes(SQInteger nSize)
{
    _HashNode *nodes=(_HashNode *)SQ_CONTAINER_ALLOC(_sharedstate, sizeof(_HashNode)*nSize);
    for(SQInteger i=0;i<nSize;i++){
        _HashNode &n = nodes[i];
        new (&n) _HashNode;
        n.next=NULL;
    }
    _numofnodes=nSize;
    _nodes=nodes;
    _firstfree=&_nodes[_numofnodes-1];
}

void SQTable::Rehash(bool force)
{
    SQInteger oldsize=_numofnodes;
    //prevent problems with the integer division
    if(oldsize<4)oldsize=4;
    _HashNode *nold=_nodes;
    SQInteger nelems=CountUsed();
    if (nelems >= oldsize-oldsize/4)  /* using more than 3/4? */
        AllocNodes(oldsize*2);
    else if (nelems <= oldsize/8 &&  /* less than 1/8? */
        oldsize > MINPOWER2)
        AllocNodes(oldsize/2);
    else if(force)
        AllocNodes(oldsize);
    else
        return;
    _usednodes = 0;
    // The old keys are distinct. The new capacity always leaves at least
    // one free slot, even on a same-size rebuild after deletions.
    for(SQInteger i = 0; i < oldsize; ++i) {
        auto &old = nold[i];
        if(sq_type(old.key) != OT_NULL) {
            auto *bucket = &_nodes[HashObj(old.key) & (_numofnodes - 1)];
            auto *dest = sq_type(bucket->key) == OT_NULL ? bucket : _firstfree;
            _Swap(dest->key, old.key);
            _Swap(dest->val, old.val);
            const bool room = FinishInsertion(bucket, dest);
            assert(room);
            (void)room;
        }
        old.~_HashNode();
    }
    SQ_CONTAINER_FREE(_sharedstate, nold, oldsize*sizeof(_HashNode));
}

SQTable *SQTable::Clone()
{
    SQTable *nt=Create(_opt_ss(this),_numofnodes);
#ifdef _FAST_CLONE
    _HashNode *basesrc = _nodes;
    _HashNode *basedst = nt->_nodes;
    _HashNode *src = _nodes;
    _HashNode *dst = nt->_nodes;
    SQInteger n = 0;
    for(n = 0; n < _numofnodes; n++) {
        dst->key = src->key;
        dst->val = src->val;
        if(src->next) {
            assert(src->next > basesrc);
            dst->next = basedst + (src->next - basesrc);
            assert(dst != dst->next);
        }
        dst++;
        src++;
    }
    assert(_firstfree > basesrc);
    assert(_firstfree != NULL);
    nt->_firstfree = basedst + (_firstfree - basesrc);
    nt->_usednodes = _usednodes;
#else
    SQInteger ridx=0;
    SQObjectPtr key,val;
    while((ridx=Next(true,ridx,key,val))!=-1){
        nt->NewSlot(key,val);
    }
#endif
    nt->SetDelegate(_delegate);
    return nt;
}

bool SQTable::Get(const SQObjectPtr &key,SQObjectPtr &val)
{
    if(sq_type(key) == OT_NULL)
        return false;
    _HashNode *n = _Get(key, HashObj(key) & (_numofnodes - 1));
    if (n) {
        val = _realval(n->val);
        return true;
    }
    return false;
}

bool SQTable::GetRaw(const SQObjectPtr &key,SQObjectPtr &val)
{
    SQObjectPtr *slot = GetRawSlot(key);
    if(!slot) return false;
    val = *slot;
    return true;
}

bool SQTable::GetCacheSlot(const SQObjectPtr &key,SQInteger &index,
    SQObjectPtr &val)
{
    if(sq_type(key) == OT_NULL)
        return false;
    _HashNode *n = _Get(key, HashObj(key) & (_numofnodes - 1));
    if (n) {
        index = (SQInteger)(n - _nodes);
        val = _realval(n->val);
        return true;
    }
    return false;
}

// The new pair is already in its bucket or in the free node. Link it
// before advancing _firstfree. Moving a displaced pair by swapping keeps
// both owners alive, even if the input came from the displaced value.
bool SQTable::FinishInsertion(_HashNode *bucket, _HashNode *node)
{
    if(node != bucket) {
        _HashNode *home = &_nodes[HashObj(bucket->key) & (_numofnodes - 1)];
        if(bucket > node && home != bucket) {
            while(home->next != bucket) {
                assert(home->next);
                home = home->next;
            }
            home->next = node;
            _Swap(node->key, bucket->key);
            _Swap(node->val, bucket->val);
            node->next = bucket->next;
            bucket->next = NULL;
        } else {
            node->next = bucket->next;
            bucket->next = node;
        }
    }
    while(sq_type(_firstfree->key) != OT_NULL || _firstfree->next) {
        if(_firstfree == _nodes) return false;
        --_firstfree;
    }
    ++_usednodes;
    return true;
}

bool SQTable::NewSlot(const SQObjectPtr &key,const SQObjectPtr &val)
{
    assert(sq_type(key) != OT_NULL);
    const SQHash h = HashObj(key) & (_numofnodes - 1);
    _HashNode *bucket = &_nodes[h];
    if(sq_type(bucket->key) != OT_NULL || bucket->next) {
        _HashNode *existing = _Get(key, h);
        if(existing) {
            existing->val = val;
            if(_jit_epoch_guard && _sharedstate) sqtable_on_epoch_guard_mutate(this, _sharedstate);
            return false;
        }
    }
    _HashNode *dest = sq_type(bucket->key) == OT_NULL ? bucket : _firstfree;
    dest->key = key;
    dest->val = val;
    // Filling a vacant main bucket leaves both the collision chain and
    // the free cursor intact unless this was the cursor's own bucket.
    if(dest != _firstfree) ++_usednodes;
    else if(!FinishInsertion(bucket, dest)) Rehash(true);
    if(_jit_epoch_guard && _sharedstate) sqtable_on_epoch_guard_mutate(this, _sharedstate);
    return true;
}

SQInteger SQTable::Next(bool getweakrefs,const SQObjectPtr &refpos, SQObjectPtr &outkey, SQObjectPtr &outval)
{
    SQInteger idx = (SQInteger)TranslateIndex(refpos);
    while (idx < _numofnodes) {
        if(sq_type(_nodes[idx].key) != OT_NULL) {
            //first found
            _HashNode &n = _nodes[idx];
            outkey = n.key;
            outval = getweakrefs?(SQObject)n.val:_realval(n.val);
            //return idx for the next iteration
            return ++idx;
        }
        ++idx;
    }
    //nothing to iterate anymore
    return -1;
}


bool SQTable::Set(const SQObjectPtr &key, const SQObjectPtr &val)
{
    if(auto *slot = GetRawSlot(key)) {
        *slot = val;
        if (_jit_epoch_guard && _sharedstate) sqtable_on_epoch_guard_mutate(this, _sharedstate);
        return true;
    }
    return false;
}

void SQTable::_ClearNodes()
{
    for(SQInteger i = 0;i < _numofnodes; i++) { _HashNode &n = _nodes[i]; n.key.Null(); n.val.Null(); }
}

void SQTable::Finalize()
{
    _ClearNodes();
    SetDelegate(NULL);
}

void SQTable::Clear()
{
    _HashNode *oldnodes = _nodes;
    SQInteger oldnum = _numofnodes;
    _usednodes = 0;
    AllocNodes(MINPOWER2);
    if (_jit_epoch_guard && _sharedstate) sqtable_on_epoch_guard_mutate(this, _sharedstate);
    for(SQInteger i = 0; i < oldnum; i++) {
        oldnodes[i].~_HashNode();
    }
    SQ_CONTAINER_FREE(_sharedstate, oldnodes, sizeof(_HashNode) * oldnum);
}
