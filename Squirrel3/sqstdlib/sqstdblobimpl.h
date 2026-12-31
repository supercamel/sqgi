/*  see copyright notice in squirrel.h */
#ifndef _SQSTD_BLOBIMPL_H_
#define _SQSTD_BLOBIMPL_H_

#include <limits.h>

struct SQBlob : public SQStream
{
    SQBlob(SQInteger size) {
        if(size < 0) size = 0;
        _size = size;
        _allocated = size;
        _buf = size > 0 ? (unsigned char *)sq_malloc(size) : NULL;
        if(_buf) {
            memset(_buf, 0, _size);
        } else {
            _size = 0;
            _allocated = 0;
        }
        _ptr = 0;
        _owns = true;
    }
    virtual ~SQBlob() {
        if(_buf) sq_free(_buf, _allocated);
    }
    SQInteger Write(void *buffer, SQInteger size) {
        if(size < 0) return -1;
        if(size == 0) return 0;
        bool aliased = _buf && (const unsigned char *)buffer >= _buf &&
                       (const unsigned char *)buffer < _buf + _allocated;
        SQInteger src_off = aliased ? (SQInteger)((const unsigned char *)buffer - _buf) : 0;
        if(!CanAdvance(size)) {
            if(size > INT_MAX - _ptr) return -1;
            if(!GrowBufOf(_ptr + size - _size)) return -1;
        }
        const void *src = aliased ? (const void *)(_buf + src_off) : buffer;
        memmove(&_buf[_ptr], src, size);
        _ptr += size;
        return size;
    }
    SQInteger Read(void *buffer,SQInteger size) {
        if(size <= 0) return 0;
        SQInteger n = size;
        if(!CanAdvance(size)) {
            if((_size - _ptr) > 0)
                n = _size - _ptr;
            else return 0;
        }
        memcpy(buffer, &_buf[_ptr], n);
        _ptr += n;
        return n;
    }
    bool Resize(SQInteger n) {
        if(!_owns || n < 0 || n > INT_MAX) return false;
        if(n == 0) {
            if(_buf) sq_free(_buf, _allocated);
            _buf = NULL;
            _allocated = 0;
            _size = 0;
            _ptr = 0;
            return true;
        }
        if(n != _allocated) {
            unsigned char *newbuf = (unsigned char *)sq_malloc(n);
            if(!newbuf) return false;
            memset(newbuf,0,n);
            if(_buf && _size > 0) {
                if(_size > n)
                    memcpy(newbuf,_buf,n);
                else
                    memcpy(newbuf,_buf,_size);
            }
            if(_buf) sq_free(_buf,_allocated);
            _buf=newbuf;
            _allocated = n;
            if(_size > _allocated)
                _size = _allocated;
            if(_ptr > _allocated)
                _ptr = _allocated;
        }
        return true;
    }
    bool GrowBufOf(SQInteger n)
    {
        if(n < 0 || n > INT_MAX - _size) return false;
        SQInteger target = _size + n;
        if(target > _allocated) {
            SQInteger doubled = (_size <= INT_MAX / 2) ? (_size * 2) : INT_MAX;
            SQInteger newcap = target > doubled ? target : doubled;
            if(!Resize(newcap)) return false;
        }
        _size = target;
        return true;
    }
    bool CanAdvance(SQInteger n) {
        if(n < 0 || n > _size - _ptr) return false;
        return true;
    }
    SQInteger Seek(SQInteger offset, SQInteger origin) {
        switch(origin) {
            case SQ_SEEK_SET:
                if(offset > _size || offset < 0) return -1;
                _ptr = offset;
                break;
            case SQ_SEEK_CUR:
                if(offset < -_ptr || offset > _size - _ptr) return -1;
                _ptr += offset;
                break;
            case SQ_SEEK_END:
                if(offset > 0 || offset < -_size) return -1;
                _ptr = _size + offset;
                break;
            default: return -1;
        }
        return 0;
    }
    bool IsValid() {
        return _size == 0 || _buf?true:false;
    }
    bool EOS() {
        return _ptr == _size;
    }
    SQInteger Flush() { return 0; }
    SQInteger Tell() { return _ptr; }
    SQInteger Len() { return _size; }
    SQUserPointer GetBuf(){ return _buf; }
private:
    SQInteger _size;
    SQInteger _allocated;
    SQInteger _ptr;
    unsigned char *_buf;
    bool _owns;
};

#endif //_SQSTD_BLOBIMPL_H_
