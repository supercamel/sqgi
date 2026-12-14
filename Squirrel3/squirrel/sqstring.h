/*  see copyright notice in squirrel.h */
#ifndef _SQSTRING_H_
#define _SQSTRING_H_

inline SQHash _hashstr (const SQChar *s, size_t l)
{
	SQHash h = (SQHash)l;  /* seed */
	size_t step = (l >> 5) + 1;  /* if string is too long, don't hash all its chars */
	size_t l1;
	for (l1 = l; l1 >= step; l1 -= step)
		h = h ^ ((h << 5) + (h >> 2) + ((unsigned short)s[l1 - 1]));
	return h;
}

struct SQString : public SQRefCounted
{
    SQString(){}
    ~SQString(){}
public:
    static SQString *Create(SQSharedState *ss, const SQChar *, SQInteger len = -1 );
    static SQString *CreateUninterned(SQSharedState *ss, SQInteger len, SQInteger alloclen = -1);
    // Take a reference immediately. Slice and ChangeCase require a valid range.
    SQString *Strip(const SQString *chars, bool left, bool right);
    SQString *ChangeCase(SQInteger start, SQInteger end, bool upper);
    SQString *Slice(SQInteger start, SQInteger length);
    SQInteger Next(const SQObjectPtr &refpos, SQObjectPtr &outkey, SQObjectPtr &outval);
    void Release();
    SQHash Hash()
    {
        if(!_hashvalid) {
            _hash = ::_hashstr(_val, _len);
            _hashvalid = true;
        }
        return _hash;
    }
    SQSharedState *_sharedstate;
    SQString *_next; //chain for the string table
    SQInteger _len;
    SQInteger _alloclen;
    SQHash _hash;
    bool _hashvalid;
    bool _instringtable;
    SQChar _val[1];
};



#endif //_SQSTRING_H_
